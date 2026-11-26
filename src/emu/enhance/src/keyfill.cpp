// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "engine.h"

#include <kernel/process.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace eka2l1::enhance {
    // How far a triangle is grown before it is filled, in guest pixels. The
    // guest's corners are fixed point and the GPU's are floats: without it a
    // corner that lies on a pixel's border can fall on either side.
    static constexpr float GROW = 1.0f / 32.0f;

    // The key colour as a pixel of this format, and the pixel's size.
    static bool key_pixel(const texture_format format, std::uint32_t &raw, std::uint32_t &size) {
        switch (format) {
        case FORMAT_RGB444:
            raw = 0x0F0F;
            size = 2;
            return true;
        case FORMAT_ARGB4444:
            raw = 0xFF0F;
            size = 2;
            return true;
        case FORMAT_RGB565:
            raw = 0xF81F;
            size = 2;
            return true;
        case FORMAT_RGB555:
            raw = 0x7C1F;
            size = 2;
            return true;
        case FORMAT_ARGB1555:
            raw = 0xFC1F;
            size = 2;
            return true;
        case FORMAT_RGB888:
            raw = 0xFF00FF;
            size = 3;
            return true;
        case FORMAT_XRGB8888:
            raw = 0x00FF00FF;
            size = 4;
            return true;
        case FORMAT_ARGB8888:
            raw = 0xFFFF00FF;
            size = 4;
            return true;
        default:
            // Paletted and single-channel buffers have no such colour.
            return false;
        }
    }

    static bool write_guest(kernel::process *pr, std::uint32_t addr, const std::uint8_t *from, std::uint32_t size) {
        while (size) {
            const std::uint32_t chunk = std::min<std::uint32_t>(size, 0x1000 - (addr & 0xFFF));
            void *to = pr->get_ptr_on_addr_space(addr);
            if (!to) {
                return false;
            }

            std::memcpy(to, from, chunk);
            from += chunk;
            addr += chunk;
            size -= chunk;
        }

        return true;
    }

    std::uint64_t fill_key(kernel::process *pr, const target_ref &target, const vertex *corners, const std::size_t count) {
        std::uint32_t raw = 0, size = 0;
        if (!pr || !key_pixel(target.format, raw, size) || !target.width || !target.height) {
            return 0;
        }

        const std::uint32_t pitch = target.pitch ? target.pitch : target.width * size;
        if (pitch < target.width * size) {
            return 0;
        }

        // One row of key pixels, written from as far as a span needs. It is
        // kept between calls: a profile without an end hook fills after every
        // triangle. Only the thread that runs the guest comes here.
        static std::vector<std::uint8_t> row;
        static std::uint32_t row_raw = 0, row_size = 0;
        if (row.size() != std::size_t(target.width) * size || row_raw != raw || row_size != size) {
            row.resize(std::size_t(target.width) * size);
            for (std::uint32_t x = 0; x < target.width; x++) {
                std::memcpy(row.data() + std::size_t(x) * size, &raw, size);
            }
            row_raw = raw;
            row_size = size;
        }

        const float width = static_cast<float>(target.width);
        const float height = static_cast<float>(target.height);
        std::uint64_t written = 0;

        for (std::size_t first = 0; first + 3 <= count; first += 3) {
            const vertex *v = corners + first;

            // The GPU draws nothing for a triangle without area.
            const float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
            if (area == 0.0f) {
                continue;
            }

            const float top = std::min({ v[0].y, v[1].y, v[2].y }) - GROW;
            const float bottom = std::max({ v[0].y, v[1].y, v[2].y }) + GROW;
            if (!(bottom >= 0.0f) || !(top < height)) {
                continue;
            }

            const int first_row = static_cast<int>(std::floor(std::max(top, 0.0f)));
            const int last_row = static_cast<int>(std::floor(std::min(bottom, height - 1.0f)));

            for (int y = first_row; y <= last_row; y++) {
                // The part of the triangle inside this row of pixels is a
                // convex polygon: its corners are the triangle's corners that
                // lie in the row and the points where an edge crosses the
                // row's upper or lower border.
                const float band_top = static_cast<float>(y) - GROW;
                const float band_bottom = static_cast<float>(y + 1) + GROW;
                float left = INFINITY, right = -INFINITY;

                for (int n = 0; n < 3; n++) {
                    const vertex &a = v[n];
                    const vertex &b = v[(n + 1) % 3];

                    if (a.y >= band_top && a.y <= band_bottom) {
                        left = std::min(left, a.x);
                        right = std::max(right, a.x);
                    }

                    if (a.y == b.y) {
                        continue;
                    }

                    for (const float border : { band_top, band_bottom }) {
                        if ((border - a.y) * (border - b.y) <= 0.0f) {
                            const float x = a.x + (border - a.y) / (b.y - a.y) * (b.x - a.x);
                            left = std::min(left, x);
                            right = std::max(right, x);
                        }
                    }
                }

                left -= GROW;
                right += GROW;
                if (!(right >= 0.0f) || !(left < width)) {
                    continue;
                }

                const std::uint32_t from = static_cast<std::uint32_t>(std::floor(std::max(left, 0.0f)));
                const std::uint32_t to = static_cast<std::uint32_t>(std::floor(std::min(right, width - 1.0f)));
                const std::uint32_t pixels = to - from + 1;

                if (write_guest(pr, target.pixels + static_cast<std::uint32_t>(y) * pitch + from * size, row.data(), pixels * size)) {
                    written += pixels;
                }
            }
        }

        return written;
    }

    // A colour (0xAABBGGRR) as a pixel of a format that can hold the key colour.
    static std::uint32_t encode_pixel(const texture_format format, const std::uint32_t rgba) {
        const std::uint32_t r = rgba & 0xFF, g = (rgba >> 8) & 0xFF, b = (rgba >> 16) & 0xFF;
        switch (format) {
        case FORMAT_RGB444:
            return ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
        case FORMAT_ARGB4444:
            return 0xF000 | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
        case FORMAT_RGB565:
            return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        case FORMAT_RGB555:
            return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
        case FORMAT_ARGB1555:
            return 0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
        case FORMAT_ARGB8888:
            return 0xFF000000 | (r << 16) | (g << 8) | b;
        default:
            return (r << 16) | (g << 8) | b;
        }
    }

    std::uint64_t unkey(kernel::process *pr, const target_ref &target, const std::uint32_t *picture, const std::uint32_t width,
        const std::uint32_t height, const float scale) {
        std::uint32_t raw = 0, size = 0;
        if (!pr || !picture || !key_pixel(target.format, raw, size) || !target.width || !target.height) {
            return 0;
        }

        const std::uint32_t pitch = target.pitch ? target.pitch : target.width * size;
        if (pitch < target.width * size) {
            return 0;
        }

        const std::uint32_t mask = (size == 4) ? 0xFFFFFFFF : ((1U << (size * 8)) - 1);
        // The colour bits only: a 12-bit screen keeps its top four bits as it likes.
        const std::uint32_t colour_mask = (target.format == FORMAT_RGB444) ? 0x0FFF
            : (target.format == FORMAT_ARGB4444)                         ? 0x0FFF
            : (target.format == FORMAT_ARGB1555)                         ? 0x7FFF
            : (target.format == FORMAT_ARGB8888 || target.format == FORMAT_XRGB8888) ? 0xFFFFFF
                                                                         : mask;

        std::vector<std::uint8_t> row(std::size_t(target.width) * size);
        std::uint64_t written = 0;

        for (std::uint32_t y = 0; y < target.height; y++) {
            const std::uint32_t at = target.pixels + y * pitch;
            const void *from = pr->get_ptr_on_addr_space(at);
            // A row may cross a page; read it the way it is written.
            bool readable = from && ((at & 0xFFF) + row.size() <= 0x1000);
            if (readable) {
                std::memcpy(row.data(), from, row.size());
            } else {
                readable = true;
                for (std::size_t done = 0; done < row.size();) {
                    const std::uint32_t addr = at + static_cast<std::uint32_t>(done);
                    const std::size_t chunk = std::min<std::size_t>(row.size() - done, 0x1000 - (addr & 0xFFF));
                    const void *part = pr->get_ptr_on_addr_space(addr);
                    if (!part) {
                        readable = false;
                        break;
                    }
                    std::memcpy(row.data() + done, part, chunk);
                    done += chunk;
                }
            }
            if (!readable) {
                continue;
            }

            const std::uint32_t source_y = std::min<std::uint32_t>(height - 1, static_cast<std::uint32_t>((y + 0.5f) * scale));
            bool changed = false;
            for (std::uint32_t x = 0; x < target.width; x++) {
                std::uint32_t pixel = 0;
                std::memcpy(&pixel, row.data() + std::size_t(x) * size, size);
                if ((pixel & colour_mask) != (raw & colour_mask)) {
                    continue;
                }

                const std::uint32_t source_x = std::min<std::uint32_t>(width - 1, static_cast<std::uint32_t>((x + 0.5f) * scale));
                const std::uint32_t value = encode_pixel(target.format, picture[std::size_t(source_y) * width + source_x])
                    | (pixel & mask & ~colour_mask);
                std::memcpy(row.data() + std::size_t(x) * size, &value, size);
                changed = true;
                written++;
            }

            if (changed) {
                write_guest(pr, at, row.data(), static_cast<std::uint32_t>(row.size()));
            }
        }

        return written;
    }
}
