// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The "audio" section of GET /v1/web/diag (web/diag.h): whether the sound the
// guest makes reaches the page without gaps.
//
// Sound goes guest streams -> mixer thread -> ring in wasm memory -> the
// page's AudioWorklet (drivers/audio/backend/web/audio_web.h). The section is
//
//   rate            frames per second the mixer produces (the AudioContext's
//                   rate once the page has one)
//   attached        the page's worklet plays from the ring; until then the
//                   mixer throws its output away
//   capacity, fill  the ring's size and what waits in it now, in frames
//   targetMs        how much the mixer keeps queued ahead of the worklet
//   sounding        the block mixed last was not silence
//   streams         streams the guest has open, as of the last mix
//   playing         those of them that play
//                   (the mixer mixes nothing while the page's output is
//                   suspended and the ring is full, so these three are then
//                   as old as the suspension)
//   streamsCutShort streams ended because their source gave less than asked
//                   for; a clip that simply reached its end counts too
//   guest           the guest's PCM and MP3 streams (dsp_shared.cpp):
//     starvedFrames   frames a playing stream filled with silence because the
//                     game had not written them yet (in the stream's own
//                     frames)
//     starvedTurns    mixer turns in which that happened: each is a gap heard
//                     as a crackle, the game's (or the emulation's) lateness,
//                     not the browser's
//     streams         each stream open now: rate, channels, playing, pausing
//                     and the frames it has played
//   clips           the audio player's MP3 files (a song a game keeps as a
//                   file; player_minimp3.cpp):
//     opened          files and descriptors opened
//     refused         those refused because they hold no MP3, which is all the
//                     player decodes in this build: the game was told "not
//                     supported" and plays without that sound
//     durationMs      the length of the clip opened last
//     decodedMs       how far into the clip that played last the mixer has
//                     decoded: the place being heard, give or take a frame and
//                     what waits in the ring
//     positionMs      the position the game was told when it asked last
//     positionReads   times it asked; a game that times itself by its song
//                     asks every frame
//   mixer           the mixer thread:
//     intervalMs      how long it sleeps between two top-ups
//     lateAfterMs     a wakeup this much later than asked for counts as late
//     wakeups         times it woke
//     late            wakeups that came late
//     stalled         of those, the ones later than targetMs after the sleep
//                     began: the ring's whole reserve was played meanwhile
//     lateMs          how much later than asked for, summed over late wakeups
//     worstLateMs     the worst one
//     dry             wakeups that found the ring empty while the worklet was
//                     attached and the mix had sound
//     frames          frames mixed
//     busyMs          time spent mixing
//     slow            turns in which mixing took lateAfterMs or longer: the
//                     mixer was held up inside the emulator (a stream's
//                     source, which for an MP3 stream decodes there, or the
//                     stream lock), which is no late wakeup
//   worklet         what the page's worklet counted into the ring:
//     blocks          blocks the browser asked it for
//     underruns       blocks it could not fill while `sounding` was set
//     underrunFrames  frames missing from them (it plays silence instead)
//     gaps            runs of such blocks, which is what is heard as one gap
//
// All but rate, attached, capacity, fill, targetMs, sounding, streams,
// playing, the guest's streams and the clips' three times are totals since
// the page loaded; the worklet's wrap at 2^32. An empty ring while the game is silent is no
// underrun: the worklet looks at `sounding` to tell.

#include <web/diag.h>
#include <web/state.h>

#include <common/webdiag/audio.h>
#include <drivers/audio/backend/web/audio_web.h>

namespace eka2l1::web {
    control::json diag_audio(emulator &state) {
        // Created once before the first request and never replaced.
        auto *driver = static_cast<drivers::web_audio_driver *>(state.audio_driver.get());
        if (!driver) {
            return control::json(control::json::object{});
        }

        const drivers::web_audio_ring &ring = *driver->ring();
        control::json::array stream_list;
        for (const auto &info : driver->describe_streams()) {
            stream_list.push_back(control::json({ { "rate", info.rate }, { "channels", static_cast<std::uint32_t>(info.channels) },
                { "playing", info.playing }, { "pausing", info.pausing }, { "frames", static_cast<double>(info.frames_played) } }));
        }
        const webdiag::audio_counters &counters = webdiag::audio;
        const auto ms = [](const std::atomic<std::uint64_t> &us) {
            return static_cast<double>(us.load(std::memory_order_relaxed)) / 1000.0;
        };
        const auto total = [](const std::atomic<std::uint64_t> &count) {
            return static_cast<double>(count.load(std::memory_order_relaxed));
        };

        const std::uint32_t fill = ring.write_pos.load(std::memory_order_relaxed) - ring.read_pos.load(std::memory_order_relaxed);

        return control::json({
            { "rate", ring.sample_rate },
            { "attached", ring.consumer_attached.load(std::memory_order_relaxed) != 0 },
            { "capacity", ring.capacity },
            // The two positions are read one after the other while both move.
            { "fill", fill <= ring.capacity ? fill : 0 },
            { "targetMs", drivers::WEB_AUDIO_TARGET_FILL_MS },
            { "sounding", ring.sounding.load(std::memory_order_relaxed) != 0 },
            { "streams", counters.streams.load(std::memory_order_relaxed) },
            { "playing", counters.streams_playing.load(std::memory_order_relaxed) },
            { "streamsCutShort", total(counters.streams_cut_short) },
            { "guest", control::json({
                           { "starvedFrames", total(counters.starved_frames) },
                           { "starvedTurns", total(counters.starved_turns) },
                           { "streams", control::json(stream_list) },
                       }) },
            { "clips", control::json({
                           { "opened", total(counters.clips_opened) },
                           { "refused", total(counters.clips_refused) },
                           { "durationMs", ms(counters.clip_duration_us) },
                           { "decodedMs", ms(counters.clip_decoded_us) },
                           { "positionMs", ms(counters.clip_position_us) },
                           { "positionReads", total(counters.clip_position_reads) },
                       }) },
            { "mixer", control::json({
                           { "intervalMs", drivers::WEB_AUDIO_MIX_INTERVAL_MS },
                           { "lateAfterMs", drivers::WEB_AUDIO_LATE_WAKEUP_MS },
                           { "wakeups", total(counters.wakeups) },
                           { "late", total(counters.late_wakeups) },
                           { "stalled", total(counters.stalled_wakeups) },
                           { "lateMs", ms(counters.late_us) },
                           { "worstLateMs", ms(counters.worst_late_us) },
                           { "dry", total(counters.dry_wakeups) },
                           { "frames", total(counters.frames_mixed) },
                           { "busyMs", ms(counters.busy_us) },
                           { "slow", total(counters.slow_mixes) },
                       }) },
            { "worklet", control::json({
                             { "blocks", ring.blocks.load(std::memory_order_relaxed) },
                             { "underruns", ring.underruns.load(std::memory_order_relaxed) },
                             { "underrunFrames", ring.underrun_frames.load(std::memory_order_relaxed) },
                             { "gaps", ring.gaps.load(std::memory_order_relaxed) },
                         }) },
        });
    }
}
