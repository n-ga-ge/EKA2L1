// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <control/api.h>
#include <enhance/enhance.h>
#include <enhance/expr.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eka2l1 {
    class kernel_system;

    namespace arm {
        class core;
    }

    namespace kernel {
        class process;
    }
}

namespace eka2l1::enhance {
    class layer;

    // What one hit of a debug hook recorded.
    struct hit {
        std::array<std::uint32_t, 16> regs;
        std::uint32_t cpsr;
        std::vector<std::uint32_t> stack;
        std::vector<double> values;
        std::string thread;
    };

    // A hook set by hand over the control API, to look at a function.
    struct debug_hook {
        std::uint32_t id = 0;
        std::string image;
        std::uint32_t hash = 0;
        std::uint32_t offset = 0;
        std::uint32_t limit = 16;
        std::uint32_t stack_words = 0;
        bool skip = false;
        expr ret;
        std::vector<expr> watch;

        std::uint64_t hits = 0;
        std::vector<hit> captured;
        std::vector<std::uint32_t> addresses;
    };

    struct vertex_spec {
        expr x, y, z, w, u, v, color, r, g, b, a, row;
    };

    struct texture_spec {
        bool present = false;
        expr id, pixels, width, height, pitch, palette, key;
        texture_format format = FORMAT_NONE;
        texture_format palette_format = FORMAT_NONE;
        std::uint32_t palette_stride = 0;
        std::uint32_t palette_rows = 0;
        std::uint32_t palette_row_stride = 0;
    };

    struct target_spec {
        bool present = false;
        expr pixels, width, height, pitch;
        texture_format format = FORMAT_NONE;
    };

    enum hook_kind : std::uint8_t {
        KIND_BEGIN,
        KIND_END,
        KIND_DRAW,
        KIND_SET,
        // The guest is about to read its own picture (blend over it, copy
        // it): put back what the screen shows where it has the key colour.
        KIND_RESOLVE
    };

    enum draw_mode : std::uint8_t {
        MODE_TRIANGLES,
        MODE_FAN,
        MODE_STRIP
    };

    // One hook of the loaded profile.
    struct profile_hook {
        std::string image;
        std::uint32_t hash = 0;
        std::uint32_t offset = 0;
        hook_kind kind = KIND_DRAW;
        expr when;

        draw_mode mode = MODE_TRIANGLES;
        expr count;
        expr pointer;
        vertex_spec fields;
        texture_spec texture;
        blend_mode blend = BLEND_NONE;
        depth_mode depth = DEPTH_NONE;
        bool skip = false;
        expr ret;

        std::vector<std::pair<std::uint32_t, expr>> sets;
        target_spec target;

        std::uint64_t hits = 0;
        std::uint64_t faults = 0;
        std::vector<std::uint32_t> addresses;
    };

    // Bytes of one pixel of this format; zero for none.
    std::uint32_t pixel_size(texture_format format);

    /**
     * Fill every pixel these triangles touch (three corners each) in the
     * buffer the guest's rasteriser draws into, in the key colour.
     *
     * \returns The number of pixels written; zero when the target's format
     *          cannot hold the key colour or its memory is not mapped.
     */
    std::uint64_t fill_key(kernel::process *pr, const target_ref &target, const vertex *corners, std::size_t count);

    /**
     * Replace every pixel in the key colour in the buffer the guest's
     * rasteriser draws into with the colour of the picture given, which is
     * `width` by `height` pixels, the target's size times `scale` (0xAABBGGRR,
     * the top row first): each pixel takes the one at its centre.
     *
     * \returns The number of pixels written.
     */
    std::uint64_t unkey(kernel::process *pr, const target_ref &target, const std::uint32_t *picture,
        std::uint32_t width, std::uint32_t height, float scale);

    class engine {
    public:
        explicit engine(system *sys);
        ~engine();

        static engine &of(system *sys);

        control::response route(const control::request &req);

        void set_sink(sink *target);
        void set_replace(bool replace);
        std::shared_ptr<const frame> last_frame();
        bool decode(std::uint32_t process_uid, const texture_ref &texture, std::vector<std::uint32_t> &rgba);

        // The same with the kernel lock already held, and a hash of the bytes
        // a texture is made of, to see whether it changed without decoding it.
        bool decode_locked(std::uint32_t process_uid, const texture_ref &texture, std::vector<std::uint32_t> &rgba);
        bool hash_locked(std::uint32_t process_uid, const texture_ref &texture, std::uint64_t &hash);

        // A texture with palette rows as its texel indices (width times
        // height bytes) and its table (entries times rows 0xAABBGGRR words,
        // the key's entry transparent in every row). With the kernel lock held.
        bool decode_table_locked(std::uint32_t process_uid, const texture_ref &texture, std::vector<std::uint8_t> &indices,
            std::vector<std::uint32_t> &table);

        /**
         * The guest is presenting its screen. The frame being captured, if it
         * has triangles, is the one in that picture: complete it now, not at
         * the next frame boundary, which comes after the picture was shown.
         */
        void complete_at_present();

        void exports_of(const std::string &image, std::uint32_t ordinal, std::vector<std::uint32_t> &addresses,
            std::vector<kernel::process *> &processes);

        void add_native(const std::string &image, std::uint32_t hash, std::uint32_t offset, native_hook func,
            std::uint32_t ordinal = 0);

    private:
        // Where a hooked address leads: a debug hook, a profile hook or a native one, for
        // the process the code is loaded in.
        enum target_kind : std::uint8_t {
            TARGET_PROFILE,
            TARGET_DEBUG,
            TARGET_NATIVE
        };

        struct target {
            target_kind kind;
            std::uint32_t index;
            kernel::process *process;
        };

        struct native_entry {
            std::string image;
            std::uint32_t hash = 0;
            std::uint32_t offset = 0;
            std::uint32_t ordinal = 0; // an export of a ROM image instead of an offset
            native_hook func;
            std::vector<std::uint32_t> addresses;
        };

        system *sys_;
        std::mutex lock_;

        arm::core *hooked_core_ = nullptr;
        bool callbacks_registered_ = false;

        std::vector<debug_hook> debug_hooks_;
        std::uint32_t next_debug_id_ = 1;
        std::vector<native_entry> native_hooks_;

        std::string profile_name_;
        std::vector<profile_hook> profile_hooks_;
        name_table names_;
        std::vector<double> vars_;
        std::uint32_t viewport_width_ = 176, viewport_height_ = 208;
        bool has_begin_ = false, has_end_ = false;

        std::unordered_map<std::uint32_t, std::vector<target>> targets_;

        std::unique_ptr<frame> current_;
        std::shared_ptr<const frame> last_;
        std::uint64_t frame_counter_ = 0;
        std::uint64_t dropped_draws_ = 0;
        std::vector<vertex> scratch_;
        // The textures of the frame being captured by a hash of what names
        // them, and the one the last draw used.
        std::unordered_multimap<std::uint32_t, std::uint32_t> texture_index_;
        std::int32_t last_texture_ = -1;
        std::size_t reserve_vertices_ = 0, reserve_draws_ = 0;

        bool replace_ = false;
        sink *sink_ = nullptr;

        // The target the last `begin` hook read, for frames that start
        // without one (after a present completed the frame before).
        bool has_target_ = false;
        target_ref target_;
        std::uint64_t key_pixels_ = 0;
        // The key colour is in the target (`keyed_target_`) and was not
        // resolved since: a `resolve` hook has something to do.
        bool keyed_ = false;
        target_ref keyed_target_;
        kernel::process *keyed_process_ = nullptr;
        std::uint64_t resolves_ = 0, resolved_pixels_ = 0;
        // Vertices of the frame being captured that are filled in the target already.
        std::size_t filled_ = 0;
        // Ranges of the frame's vertices whose drawing the guest skipped, keyed
        // into the target when the frame ends (profiles with an end hook).
        std::vector<std::pair<std::size_t, std::size_t>> skipped_;

        std::unique_ptr<layer> layer_;

        kernel_system *kern();

        // Both need the kernel lock and lock_ held.
        void resolve();
        void addresses_of(const std::string &image, std::uint32_t hash, std::uint32_t offset,
            std::vector<std::uint32_t> &addresses, std::vector<kernel::process *> &processes);

        void on_hook(std::uint32_t addr);
        void run_debug(debug_hook &hook, eval_context &ctx, bool &skip, std::uint32_t &ret, bool &has_ret);
        void run_profile(profile_hook &hook, std::uint16_t index, eval_context &ctx, kernel::process *pr,
            bool &skip, std::uint32_t &ret, bool &has_ret);
        void run_draw(profile_hook &hook, std::uint16_t index, eval_context &ctx);
        std::int32_t texture_of(frame &f, const texture_ref &ref);
        frame &building(kernel::process *pr);
        void note_keyed(kernel::process *pr, const target_ref &target, std::uint64_t pixels);
        void publish();
        void forget_frames();
        layer &the_layer();
        std::shared_ptr<frame> parse_frame(const control::json &body);

        void load_profile(const control::json &profile);
        void clear_profile();

        kernel::process *process_of(const control::request &req, const control::json &body);
        control::json codesegs();
        control::json threads();
        control::json sample(double milliseconds, std::size_t limit, bool guest_only);
        control::json debug_hook_json(const debug_hook &hook, bool with_hits);
        control::json status();
        control::json frame_json(const frame &f);
    };
}
