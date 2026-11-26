// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Keys and touches on their way from the page to the guest.
//
// The page calls the input exports (main.cpp) on its own thread, which must
// never wait for the emulator: handing an event to the window server takes
// the kernel lock, and the game's thread holds that lock while it waits for
// the graphics thread (a present, a pixel read-back). In Firefox a worker's
// gl.readPixels() does not return while the page's thread is busy, and a
// page's thread that waits for a lock is busy: the three then waited for each
// other for good, and a key press froze the page.
//
// So the exports only copy the event into a queue, and a thread of its own,
// which may wait, hands the queue to the window server in the order the
// events came. The control API's key and touch requests go the same way, so
// that there is one stream of events and one thread that delivers it.
#pragma once

#include <control/api.h>
#include <drivers/input/common.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <vector>

namespace eka2l1 {
    class window_server;
}

namespace eka2l1::web {
    class input_queue {
    public:
        // More presses than this waiting means that nothing takes them: new
        // presses are dropped then. A release is still taken up to twice as
        // many, because a press the guest got without its release is a key
        // stuck down.
        static constexpr std::size_t MAX_QUEUED = 1024;

        // Upper bounds of the delay classes, in microseconds; a last class
        // holds everything above.
        static constexpr std::uint32_t DELAY_BOUNDS_US[] = { 250, 500, 1000, 2000, 4000, 8000, 16000, 33000, 100000 };
        static constexpr std::size_t DELAY_CLASSES = sizeof(DELAY_BOUNDS_US) / sizeof(DELAY_BOUNDS_US[0]) + 1;
        static constexpr std::size_t RECENT_DELAYS = 512;

        struct snapshot {
            bool direct = false;
            bool thread = false;
            bool attached = false;
            std::size_t queued = 0; ///< Waiting, the one being delivered included.
            std::uint64_t posted = 0;
            std::uint64_t delivered = 0;
            std::uint64_t dropped_full = 0;
            std::uint64_t dropped_detached = 0;
            std::uint64_t dropped_stale = 0;
            std::vector<int> held; ///< Scancodes the guest was given as down and not yet as up.
            std::uint64_t unpaired = 0; ///< Key events that did not alternate: a down for a key that was down, an up for one that was not.
            std::uint64_t delay_sum_us = 0;
            std::uint64_t delay_max_us = 0;
            std::uint64_t delay_classes[DELAY_CLASSES] = {};
            std::vector<std::uint32_t> recent_us; ///< The last delays, oldest first.
        };

    private:
        using clock = std::chrono::steady_clock;

        struct item {
            drivers::input_event event;
            clock::time_point posted;
            std::uint64_t generation;
        };

        // The queue. Held for a push or a pop, nothing else: this is the one
        // lock of the input path that the page's thread takes.
        std::mutex queue_mutex_;
        std::condition_variable queue_signal_;
        std::deque<item> queue_;
        bool thread_started_ = false;
        bool delivering_ = false; ///< The thread has taken an event out and not yet handed it over.

        // Held while an event is handed to the window server, and while the
        // window server is taken away (detach): a restart of the guest waits
        // for the delivery under way, and nothing is delivered into a window
        // server that is being destroyed. Never taken on the page's thread.
        std::mutex gate_;
        std::atomic<window_server *> server_{ nullptr };

        std::atomic<bool> attached_{ false };
        std::atomic<std::uint64_t> generation_{ 0 };
        std::atomic<bool> direct_{ false };

        // Counted on the thread that posts, the page's among them, so atomics.
        std::atomic<std::uint64_t> posted_{ 0 };
        std::atomic<std::uint64_t> dropped_full_{ 0 };
        std::atomic<std::uint64_t> dropped_detached_{ 0 };
        std::atomic<std::uint64_t> dropped_stale_{ 0 };

        // What the delivering thread counted. Held for a few stores; the
        // page's thread takes it only in the direct mode, which is a test's.
        std::mutex stats_mutex_;
        snapshot stats_;
        std::set<int> held_;
        std::uint32_t recent_[RECENT_DELAYS] = {};
        std::uint64_t recent_count_ = 0;

        void push(const drivers::input_event &evt);
        void drain();
        void deliver(item &next, const bool gated);
        void forget_guest();

    public:
        /// Starts the delivering thread. Events posted before are kept for it.
        void start();

        // From any thread, the page's too: they copy, queue and return.
        void post_key(const int scancode, const bool down);
        void post_touch(const int x, const int y, const int action, const int pointer_id);
        void post(const drivers::input_event &evt);

        /// The guest has a window server (again): events go to it from now
        /// on. Whatever was queued for one before it is dropped, as in detach().
        void attach(window_server *server);

        /// The guest's window server is about to go away. Returns once no
        /// delivery into it is running; what was queued for it is dropped.
        void detach();

        /// For tests: true makes the exports deliver on the calling thread,
        /// as the build did before it had this queue (and froze in Firefox).
        /// Waits a moment for the queue to empty first, so that the two ways
        /// do not overtake each other.
        void set_direct(const bool direct);

        void reset_counters();
        snapshot stats();
    };

    //   GET /v1/web/input     the queue, what it delivered and how long that took
    //   PATCH /v1/web/input   { "direct": bool } and/or { "reset": true }, for
    //                         tests; answers as GET does
    //
    // See input.cpp for the answer's fields.

    /// Answers the two requests above. Returns false for every other request.
    bool input_route(input_queue &queue, const control::request &req, control::response &res);
}
