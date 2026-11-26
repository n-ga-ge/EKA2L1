// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The input queue (web/input.h) and its request.
//
// GET and PATCH /v1/web/input answer
//
//   direct      true while a test has the exports deliver on the calling
//               thread, as the build did before it had the queue
//   thread      the delivering thread was started
//   attached    a guest's window server takes the events
//   queued      events waiting now, the one being handed over included
//   posted      events handed in so far (keys and touches, from the page and
//               from the control API)
//   delivered   events the window server was handed. It takes no event
//               before the guest's own window server has started, and none
//               for a key the device does not have: those count here too
//   dropped     events that were not delivered, by reason:
//     full      the queue was full (nothing took the events)
//     detached  no guest ran, or it was restarting
//     stale     the guest they were for was restarted meanwhile
//   held        the scancodes last handed over as down: after the
//               page released its keys (a pause, a restart, a hidden tab)
//               this must be empty
//   unpaired    key events that did not alternate: a down for a key that
//               was down, an up for one that was not. A source that sends a
//               down and then its up, as the page's key state does, gives
//               none unless events were lost or changed places (the ups
//               that follow a restart of the guest count: it has no key down)
//   delay       from the call that handed an event in to the window server
//               having put it in the guest's queue. That is the time the
//               emulator's lock was not free, plus, with the queue, the
//               waking of the delivering thread
//     count, meanUs, maxUs
//     classes   [{ "underUs": 250, "count": N }, ...], the last without a bound
//     recentUs  the last delays (at most 512), oldest first
//
// PATCH takes { "direct": bool } and { "reset": true } (the counters start
// over; `held` stays), together or alone. The counters are totals since the
// page loaded or the last reset.

#include <web/input.h>

#include <common/thread.h>
#include <services/window/window.h>

#include <algorithm>
#include <string>
#include <thread>

namespace eka2l1::web {
    namespace {
        bool is_release(const drivers::input_event &evt) {
            switch (evt.type_) {
            case drivers::input_event_type::key:
            case drivers::input_event_type::key_raw:
                return evt.key_.state_ == drivers::key_state::released;

            case drivers::input_event_type::touch:
                return evt.mouse_.action_ == drivers::mouse_action_release;

            default:
                return false;
            }
        }
    }

    void input_queue::start() {
        {
            const std::lock_guard<std::mutex> guard(queue_mutex_);
            if (thread_started_) {
                return;
            }
            thread_started_ = true;
        }

        std::thread([this]() { drain(); }).detach();
    }

    void input_queue::push(const drivers::input_event &evt) {
        item next{ evt, clock::now(), generation_.load() };
        posted_++;

        if (!attached_.load()) {
            dropped_detached_++;
            return;
        }

        if (direct_.load()) {
            deliver(next, false);
            return;
        }

        bool taken = false;
        {
            const std::lock_guard<std::mutex> guard(queue_mutex_);
            taken = queue_.size() < (is_release(evt) ? MAX_QUEUED * 2 : MAX_QUEUED);
            if (taken) {
                queue_.push_back(next);
            }
        }

        if (!taken) {
            dropped_full_++;
            return;
        }

        queue_signal_.notify_one();
    }

    void input_queue::post_key(const int scancode, const bool down) {
        drivers::input_event evt{};
        evt.type_ = drivers::input_event_type::key_raw;
        evt.key_.state_ = down ? drivers::key_state::pressed : drivers::key_state::released;
        evt.key_.code_ = scancode;
        push(evt);
    }

    void input_queue::post_touch(const int x, const int y, const int action, const int pointer_id) {
        drivers::input_event evt{};
        evt.type_ = drivers::input_event_type::touch;
        evt.mouse_.pos_x_ = x;
        evt.mouse_.pos_y_ = y;
        evt.mouse_.pos_z_ = 0;
        evt.mouse_.mouse_id = static_cast<std::uint32_t>(pointer_id);
        evt.mouse_.button_ = drivers::mouse_button::mouse_button_left;
        evt.mouse_.action_ = static_cast<drivers::mouse_action>(action);
        evt.mouse_.raw_screen_pos_ = false;
        push(evt);
    }

    void input_queue::post(const drivers::input_event &evt) {
        push(evt);
    }

    void input_queue::drain() {
        common::set_thread_name("Input thread");

        for (;;) {
            item next;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                queue_signal_.wait(lock, [this] { return !queue_.empty(); });
                next = queue_.front();
                queue_.pop_front();
                delivering_ = true;
            }

            deliver(next, true);

            const std::lock_guard<std::mutex> guard(queue_mutex_);
            delivering_ = false;
        }
    }

    void input_queue::deliver(item &next, const bool gated) {
        // The direct mode is the old way, which had no gate: there the page's
        // thread would wait at it for a restart of the guest.
        std::unique_lock<std::mutex> gate(gate_, std::defer_lock);
        if (gated) {
            gate.lock();
        }

        // An event from before a restart is not for the guest after it.
        window_server *const server = (next.generation == generation_.load()) ? server_.load() : nullptr;
        if (!server) {
            dropped_stale_++;
            return;
        }

        // Waits for the kernel lock, which is why this is not the page's thread.
        server->queue_input_from_driver(next.event);

        const auto delay = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - next.posted).count();
        const std::uint64_t delay_us = static_cast<std::uint64_t>(std::max<std::int64_t>(delay, 0));

        // Counted before the gate opens, so that a restart finds `held` complete.
        const std::lock_guard<std::mutex> guard(stats_mutex_);
        stats_.delivered++;
        stats_.delay_sum_us += delay_us;
        stats_.delay_max_us = std::max(stats_.delay_max_us, delay_us);

        std::size_t which = 0;
        while ((which < DELAY_CLASSES - 1) && (delay_us >= DELAY_BOUNDS_US[which])) {
            which++;
        }
        stats_.delay_classes[which]++;

        recent_[recent_count_++ % RECENT_DELAYS] = static_cast<std::uint32_t>(std::min<std::uint64_t>(delay_us, UINT32_MAX));

        if ((next.event.type_ == drivers::input_event_type::key) || (next.event.type_ == drivers::input_event_type::key_raw)) {
            if (next.event.key_.state_ == drivers::key_state::released) {
                stats_.unpaired += held_.erase(next.event.key_.code_) ? 0 : 1;
            } else {
                stats_.unpaired += held_.insert(next.event.key_.code_).second ? 0 : 1;
            }
        }
    }

    // The gate is held. What was queued, and what was down, was for a guest
    // that is gone.
    void input_queue::forget_guest() {
        {
            const std::lock_guard<std::mutex> guard(queue_mutex_);
            dropped_stale_ += queue_.size();
            queue_.clear();
        }

        const std::lock_guard<std::mutex> guard(stats_mutex_);
        held_.clear();
    }

    void input_queue::attach(window_server *server) {
        // A guest that is replaced without detach() first (no path does that
        // today) must not get the keys of the one before either.
        attached_ = false;
        generation_++;

        const std::lock_guard<std::mutex> gate(gate_);
        forget_guest();
        server_ = server;
        attached_ = (server != nullptr);
    }

    void input_queue::detach() {
        // First, so that nothing more is queued for the guest that is leaving.
        attached_ = false;
        generation_++;

        // Waits for a delivery that is under way.
        const std::lock_guard<std::mutex> gate(gate_);
        server_ = nullptr;
        forget_guest();
    }

    void input_queue::set_direct(const bool direct) {
        if (direct && !direct_.load()) {
            // What is queued goes first. A test's switch: it waits a second
            // at most, and a key that comes in meanwhile may still overtake.
            for (int i = 0; i < 1000; i++) {
                {
                    const std::lock_guard<std::mutex> guard(queue_mutex_);
                    if (queue_.empty() && !delivering_) {
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }

        direct_ = direct;
    }

    void input_queue::reset_counters() {
        posted_ = 0;
        dropped_full_ = 0;
        dropped_detached_ = 0;
        dropped_stale_ = 0;

        const std::lock_guard<std::mutex> guard(stats_mutex_);
        stats_ = snapshot{};
        recent_count_ = 0;
    }

    input_queue::snapshot input_queue::stats() {
        std::size_t queued = 0;
        bool thread = false;
        {
            const std::lock_guard<std::mutex> guard(queue_mutex_);
            queued = queue_.size() + (delivering_ ? 1 : 0);
            thread = thread_started_;
        }

        const std::lock_guard<std::mutex> guard(stats_mutex_);
        snapshot out = stats_;
        out.direct = direct_.load();
        out.thread = thread;
        out.attached = attached_.load();
        out.queued = queued;
        out.posted = posted_.load();
        out.dropped_full = dropped_full_.load();
        out.dropped_detached = dropped_detached_.load();
        out.dropped_stale = dropped_stale_.load();
        out.held.assign(held_.begin(), held_.end());

        const std::uint64_t kept = std::min<std::uint64_t>(recent_count_, RECENT_DELAYS);
        for (std::uint64_t i = recent_count_ - kept; i < recent_count_; i++) {
            out.recent_us.push_back(recent_[i % RECENT_DELAYS]);
        }

        return out;
    }

    bool input_route(input_queue &queue, const control::request &req, control::response &res) {
        if (req.path != std::vector<std::string>{ "v1", "web", "input" }) {
            return false;
        }

        if ((req.method != "GET") && (req.method != "PATCH")) {
            res = control::response::error(405, "method_not_allowed", "only GET and PATCH are supported");
            return true;
        }

        if (req.method == "PATCH") {
            control::json body;
            try {
                body = req.data();
            } catch (const std::exception &) {
                res = control::response::error(400, "bad_request", "the body is not JSON");
                return true;
            }

            // Everything is checked before anything is changed.
            const bool has_direct = body.is_object() && body.contains("direct");
            const bool has_reset = body.is_object() && body.contains("reset");
            if (!body.is_object() || (has_direct && !body["direct"].is_boolean()) || (has_reset && !body["reset"].is_boolean())
                || (!has_direct && !has_reset)) {
                res = control::response::error(400, "bad_request", "the body must be an object with \"direct\" and/or \"reset\", both booleans");
                return true;
            }

            if (has_direct) {
                queue.set_direct(body["direct"].boolean());
            }
            if (has_reset && body["reset"].boolean()) {
                queue.reset_counters();
            }
        }

        const input_queue::snapshot now = queue.stats();
        const auto number = [](const std::uint64_t value) { return static_cast<double>(value); };

        control::json::array held;
        for (const int scancode : now.held) {
            held.emplace_back(scancode);
        }

        control::json::array classes;
        for (std::size_t i = 0; i < input_queue::DELAY_CLASSES; i++) {
            classes.push_back(control::json({
                { "underUs", (i < input_queue::DELAY_CLASSES - 1) ? control::json(static_cast<int>(input_queue::DELAY_BOUNDS_US[i])) : control::json(nullptr) },
                { "count", number(now.delay_classes[i]) },
            }));
        }

        control::json::array recent;
        for (const std::uint32_t delay : now.recent_us) {
            recent.emplace_back(static_cast<double>(delay));
        }

        res = control::response::from_json({
            { "direct", now.direct },
            { "thread", now.thread },
            { "attached", now.attached },
            { "queued", static_cast<int>(now.queued) },
            { "posted", number(now.posted) },
            { "delivered", number(now.delivered) },
            { "dropped", control::json({ { "full", number(now.dropped_full) }, { "detached", number(now.dropped_detached) },
                             { "stale", number(now.dropped_stale) } }) },
            { "held", held },
            { "unpaired", number(now.unpaired) },
            { "delay", control::json({ { "count", number(now.delivered) },
                           { "meanUs", now.delivered ? number(now.delay_sum_us) / number(now.delivered) : 0.0 },
                           { "maxUs", number(now.delay_max_us) },
                           { "classes", classes },
                           { "recentUs", recent } }) },
        });
        return true;
    }
}
