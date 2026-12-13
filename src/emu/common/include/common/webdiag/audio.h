// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>

// Counters of the browser build's diagnostics (GET /v1/web/diag, section
// "audio"): the sound mixer and the ring the page plays from.
//
// They are plain atomics so the code that counts never waits: a core file adds
// to one in a single line inside `#if EKA2L1_PLATFORM(WEB)`, and the web
// frontend (web/src/diag_audio.cpp) reads them. Totals since the page loaded;
// the page works out rates from two readings.
namespace eka2l1::webdiag {
    struct audio_counters {
        // The mixer thread (drivers/audio/backend/web/audio_web.cpp). It sleeps
        // for a fixed interval and then tops the ring up, so how long a sleep
        // really took says whether the machine gives the thread time.
        std::atomic<std::uint64_t> wakeups{ 0 };
        // Wakeups that came much later than asked for (late_after_us more).
        std::atomic<std::uint64_t> late_wakeups{ 0 };
        // Of those, the ones that came so late that the ring's whole reserve
        // was played meanwhile.
        std::atomic<std::uint64_t> stalled_wakeups{ 0 };
        // How much later than asked for, summed over the late wakeups, and the
        // worst one.
        std::atomic<std::uint64_t> late_us{ 0 };
        std::atomic<std::uint64_t> worst_late_us{ 0 };
        // Wakeups that found the ring empty while the page was playing from it
        // and the game was making sound.
        std::atomic<std::uint64_t> dry_wakeups{ 0 };
        // Frames mixed (played or, with nobody listening, thrown away) and the
        // time mixing them took.
        std::atomic<std::uint64_t> frames_mixed{ 0 };
        std::atomic<std::uint64_t> busy_us{ 0 };
        // Turns in which mixing itself took as long as a late wakeup: the
        // mixer was held up inside the emulator, not by the machine.
        std::atomic<std::uint64_t> slow_mixes{ 0 };

        // Streams the guest has open and those playing, as of the last mix.
        std::atomic<std::uint32_t> streams{ 0 };
        std::atomic<std::uint32_t> streams_playing{ 0 };
        // Streams ended because their source returned less than asked for
        // (stream_web.cpp). A clip that reached its end counts as well.
        std::atomic<std::uint64_t> streams_cut_short{ 0 };

        // The guest's PCM and MP3 streams (drivers/audio/backend/dsp_shared.cpp):
        // frames a playing stream had to fill with silence because the guest had
        // not written them yet, and the mixer turns in which that happened. Each
        // such turn is a gap heard as a crackle, and it is the emulation's
        // doing (the game answered late), not the browser's.
        std::atomic<std::uint64_t> starved_frames{ 0 };
        std::atomic<std::uint64_t> starved_turns{ 0 };

        void starved(const std::uint64_t frames) {
            starved_frames.fetch_add(frames, std::memory_order_relaxed);
            starved_turns.fetch_add(1, std::memory_order_relaxed);
        }

        // The audio player's MP3 files (drivers/audio/backend/minimp3/
        // player_minimp3.cpp): sources it opened, and sources it refused
        // because they hold no MP3 (the guest is told "not supported").
        std::atomic<std::uint64_t> clips_opened{ 0 };
        std::atomic<std::uint64_t> clips_refused{ 0 };
        // Of the clip opened last, its length; of the clip that played last,
        // how far into it the mixer has decoded (the place being heard, give
        // or take a frame and what waits in the ring).
        std::atomic<std::uint64_t> clip_duration_us{ 0 };
        std::atomic<std::uint64_t> clip_decoded_us{ 0 };
        // The position the guest was told when it asked last, and how many
        // times it has asked: a game that times itself by its song asks
        // every frame.
        std::atomic<std::uint64_t> clip_position_us{ 0 };
        std::atomic<std::uint64_t> clip_position_reads{ 0 };
    };

    inline audio_counters audio;
}
