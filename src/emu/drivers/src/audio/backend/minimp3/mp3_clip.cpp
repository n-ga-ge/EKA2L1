// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <drivers/audio/backend/minimp3/mp3_clip.h>

// The implementation is compiled in mp3_minimp3.cpp.
#include <minimp3.h>

#include <algorithm>
#include <climits>
#include <cstring>

namespace eka2l1::drivers {
    namespace {
        constexpr std::size_t HEADER_SIZE = 4;
        constexpr std::size_t ID3V1_SIZE = 128;

        // A frame's sound also needs the frames before it: up to 511 bytes of their data
        // (the bit reservoir, several frames at a low bit rate) and the overlap of the one
        // before. After a seek this many frames are decoded first and thrown away.
        constexpr std::size_t PREROLL_FRAMES = 10;

        // Bytes of the ID3v2 tag the data starts with, 0 without one.
        std::size_t id3v2_size(const std::uint8_t *data, const std::size_t size) {
            if ((size < 10) || (std::memcmp(data, "ID3", 3) != 0) || ((data[6] | data[7] | data[8] | data[9]) & 0x80)) {
                return 0;
            }

            std::size_t tag = 10 + ((static_cast<std::size_t>(data[6]) << 21) | (static_cast<std::size_t>(data[7]) << 14)
                | (static_cast<std::size_t>(data[8]) << 7) | data[9]);
            if (data[5] & 0x10) {
                tag += 10; // a footer
            }

            return std::min(tag, size);
        }

        // True for the Layer III frame an encoder puts first to describe the file: it holds
        // no sound, and FFmpeg's demuxer and the phone leave it out.
        bool is_info_frame(const std::uint8_t *frame, const std::size_t size) {
            if (((frame[1] >> 1) & 3) != 1) {
                return false;
            }

            const bool mpeg1 = ((frame[1] >> 3) & 3) == 3;
            const bool mono = (frame[3] >> 6) == 3;
            const bool crc = !(frame[1] & 1);
            const std::size_t side_info = mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17);

            const auto tag_at = [&](const std::size_t at, const char *tag) {
                return (at + 4 <= size) && (std::memcmp(frame + at, tag, 4) == 0);
            };

            const std::size_t at = HEADER_SIZE + (crc ? 2 : 0) + side_info;
            return tag_at(at, "Xing") || tag_at(at, "Info") || tag_at(HEADER_SIZE + 32, "VBRI");
        }
    }

    struct mp3_clip::state {
        struct frame {
            std::uint32_t offset;
            std::uint32_t size;
        };

        std::vector<std::uint8_t> bytes;
        std::vector<frame> frames;

        std::uint32_t rate = 0;
        std::uint32_t channels = 0;
        std::uint32_t frame_samples = 0; // per channel, the same for every frame

        mp3dec_t dec;
        std::size_t next = 0; // frame decoded next
        std::size_t preroll = 0; // frames from there whose samples are thrown away
        std::uint32_t skip = 0; // samples to drop from the first frame kept
    };

    mp3_clip::mp3_clip()
        : state_(std::make_unique<state>()) {
        mp3dec_init(&state_->dec);
    }

    mp3_clip::~mp3_clip() = default;

    void mp3_clip::close() {
        state &s = *state_;
        s.bytes = {};
        s.frames = {};
        s.rate = s.channels = s.frame_samples = 0;
        s.next = s.preroll = 0;
        s.skip = 0;
        mp3dec_init(&s.dec);
    }

    bool mp3_clip::open(std::vector<std::uint8_t> bytes) {
        close();
        state &s = *state_;

        // minimp3 takes sizes as int and the frame table keeps 32-bit offsets.
        if (bytes.size() > static_cast<std::size_t>(INT_MAX)) {
            return false;
        }

        std::size_t at = id3v2_size(bytes.data(), bytes.size());
        std::size_t end = bytes.size();

        // minimp3 takes a frame when another follows it or the data ends with it, so an
        // ID3v1 tag would cost the last frame.
        if ((end - at >= ID3V1_SIZE) && (std::memcmp(bytes.data() + end - ID3V1_SIZE, "TAG", 3) == 0)) {
            end -= ID3V1_SIZE;
        }

        // Without a sample buffer minimp3 only finds the next frame.
        mp3dec_t scan;
        mp3dec_init(&scan);
        bool first = true;

        while (at < end) {
            mp3dec_frame_info_t info{};
            const int samples = mp3dec_decode_frame(&scan, bytes.data() + at, static_cast<int>(end - at), nullptr, &info);

            if (info.frame_bytes <= 0) {
                break;
            }

            if (samples > 0) {
                const std::size_t offset = at + info.frame_offset;
                const std::size_t size = info.frame_bytes - info.frame_offset;

                if (first) {
                    first = false;

                    if (is_info_frame(bytes.data() + offset, size)) {
                        at += info.frame_bytes;
                        continue;
                    }
                }

                if (s.frames.empty()) {
                    if (info.bitrate_kbps == 0) {
                        // Free format: the frames only end where the next begins, and they
                        // are decoded one at a time here.
                        break;
                    }

                    s.rate = static_cast<std::uint32_t>(info.hz);
                    s.channels = static_cast<std::uint32_t>(info.channels);
                    s.frame_samples = static_cast<std::uint32_t>(samples);
                } else if ((static_cast<std::uint32_t>(info.hz) != s.rate) || (static_cast<std::uint32_t>(samples) != s.frame_samples)) {
                    // Another stream begins; the clip's time is counted at one rate.
                    break;
                }

                s.frames.push_back({ static_cast<std::uint32_t>(offset), static_cast<std::uint32_t>(size) });
            }

            at += info.frame_bytes;
        }

        if (s.frames.empty() || !s.rate || !s.channels || !s.frame_samples) {
            close();
            return false;
        }

        s.bytes = std::move(bytes);
        return true;
    }

    bool mp3_clip::valid() const {
        return !state_->frames.empty();
    }

    std::uint32_t mp3_clip::sample_rate() const {
        return state_->rate;
    }

    std::uint32_t mp3_clip::channels() const {
        return state_->channels;
    }

    std::uint64_t mp3_clip::length() const {
        return static_cast<std::uint64_t>(state_->frames.size()) * state_->frame_samples;
    }

    std::uint64_t mp3_clip::position() const {
        const state &s = *state_;
        return static_cast<std::uint64_t>(s.next + s.preroll) * s.frame_samples + s.skip;
    }

    std::uint64_t mp3_clip::duration_us() const {
        return state_->rate ? (length() * 1000000ULL / state_->rate) : 0;
    }

    void mp3_clip::seek(const std::uint64_t sample) {
        state &s = *state_;
        mp3dec_init(&s.dec);

        if (s.frames.empty()) {
            return;
        }

        const std::size_t count = s.frames.size();
        const std::size_t index = static_cast<std::size_t>(std::min<std::uint64_t>(sample / s.frame_samples, count));

        s.preroll = std::min(index, PREROLL_FRAMES);
        s.next = index - s.preroll;
        s.skip = (index < count) ? static_cast<std::uint32_t>(sample - static_cast<std::uint64_t>(index) * s.frame_samples) : 0;
    }

    bool mp3_clip::decode(std::vector<std::int16_t> &out) {
        state &s = *state_;
        mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];

        while (s.next < s.frames.size()) {
            const state::frame &frame = s.frames[s.next++];

            mp3dec_frame_info_t info{};
            const int samples = mp3dec_decode_frame(&s.dec, s.bytes.data() + frame.offset, static_cast<int>(frame.size), pcm, &info);

            if (s.preroll) {
                s.preroll--;
                continue;
            }

            const bool decoded = (samples == static_cast<int>(s.frame_samples));

            if (!decoded || ((info.channels != 1) && (info.channels != 2))) {
                // A frame that gives nothing (its bit reservoir is missing or it is damaged)
                // still takes its time, in silence.
                std::fill(pcm, pcm + s.frame_samples * s.channels, static_cast<mp3d_sample_t>(0));
            } else if ((info.channels == 1) && (s.channels == 2)) {
                // The clip's channels are those of its first frame.
                for (std::uint32_t i = s.frame_samples; i-- > 0;) {
                    pcm[i * 2] = pcm[i * 2 + 1] = pcm[i];
                }
            } else if ((info.channels == 2) && (s.channels == 1)) {
                for (std::uint32_t i = 0; i < s.frame_samples; i++) {
                    pcm[i] = static_cast<mp3d_sample_t>((pcm[i * 2] + pcm[i * 2 + 1]) / 2);
                }
            }

            const std::uint32_t skip = s.skip;
            s.skip = 0;

            out.insert(out.end(), pcm + skip * s.channels, pcm + s.frame_samples * s.channels);
            return true;
        }

        return false;
    }
}
