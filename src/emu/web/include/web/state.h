// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <common/sync.h>
#include <common/vecx.h>
#include <config/app_settings.h>
#include <config/config.h>
#include <control/native.h>
#include <control/service.h>
#include <drivers/sensor/sensor.h>
#include <system/epoc.h>
#include <web/input.h>

namespace eka2l1 {
    class window_server;

    namespace drivers {
        class graphics_driver;
        class audio_driver;
        class graphics_command_builder;
    }

    namespace epoc {
        struct screen;
    }
}

namespace eka2l1::web {
    // State of the emulator in the browser. Same shape as the Android frontend:
    // a graphics thread owning the WebGL context and an OS thread running the
    // guest, with the page driving both through the control API.
    struct emulator {
        std::unique_ptr<system> symsys;
        std::unique_ptr<drivers::graphics_driver> graphics_driver;
        std::unique_ptr<drivers::audio_driver> audio_driver;
        std::unique_ptr<drivers::sensor_driver> sensor_driver;
        std::unique_ptr<config::app_settings> app_settings;

        config::state conf;
        window_server *winserv = nullptr;

        std::atomic<bool> should_emu_quit{ false };
        std::atomic<bool> should_emu_pause{ false };
        std::atomic<bool> stage_two_inited{ false };
        std::atomic<bool> has_surface{ false };
        std::atomic<std::uint64_t> frames{ 0 };
        // When the newest of them was presented (eka2l1_web_frame_time).
        std::atomic<double> frame_time{ 0.0 };

        common::semaphore pause_sema;
        common::event graphics_init_done;

        std::vector<std::size_t> screen_change_handles;
        std::size_t system_reset_cbh = 0;
        int present_status = 0;

        // Canvas the graphics thread renders to, and its backing size in
        // pixels. Only the graphics thread changes it; the guest's thread
        // reads it for every frame it draws, so it is kept in one word
        // (pack_size), whose halves are always read and written together.
        std::string canvas_selector;
        std::atomic<std::uint64_t> surface_packed{ 0 };

        // Size the page asked for, packed the same way; the graphics thread,
        // which owns the canvas, applies it before the next present. Zero
        // means no request. One word, so that a frame between the page's
        // writes of the width and the height cannot take one without the
        // other and lose the request.
        std::atomic<std::uint64_t> wanted_size{ 0 };

        static std::uint64_t pack_size(const int width, const int height) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(width)) << 32) | static_cast<std::uint32_t>(height);
        }

        static eka2l1::vec2 unpack_size(const std::uint64_t packed) {
            return eka2l1::vec2(static_cast<int>(static_cast<std::uint32_t>(packed >> 32)), static_cast<int>(static_cast<std::uint32_t>(packed)));
        }

        eka2l1::vec2 surface_size() const {
            return unpack_size(surface_packed.load(std::memory_order_acquire));
        }

        // Draw the guest screen through the driver's upscale shader instead of
        // plain nearest/linear filtering. The page's choice is handed to the
        // graphics thread the same way as the size.
        std::atomic<bool> use_upscale_shader{ false };
        std::mutex wanted_shader_lock;
        std::string wanted_shader;
        std::atomic<bool> wanted_shader_pending{ false };

        std::unique_ptr<std::thread> os_thread;

        // Keys and touches from the page, and the thread that hands them to
        // the window server (web/input.h).
        input_queue input;

        // Serializes control requests with boot/launch/close.
        std::recursive_mutex control_mutex;
        std::shared_ptr<control::native_backend> control_backend;
        std::unique_ptr<control::service> control_service;

        void stage_one();
        bool stage_two();

        void on_system_reset(system *the_sys);
        /// Looks the guest's window server up again and gives it to the input
        /// queue: after a reset, and after one that may have failed half-way.
        void find_window_server();
        void register_draw_callback();
        void draw(drivers::graphics_command_builder &builder, epoc::screen *scr);

        void start_graphics_thread();
        void start_os_thread();
        bool boot_device(int index);
        void close_session();

    };
}
