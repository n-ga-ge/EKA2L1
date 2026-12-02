// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace eka2l1::drivers {
    // A whole MP3 file held in memory, for the audio player of builds without FFmpeg
    // (player_minimp3.h). Opening finds every frame once, so the length is known and a
    // position can be sought; the frames are then decoded in order with minimp3.
    //
    // Time is counted as the FFmpeg player counts it, which is how the phone's MP3
    // controller does: every frame of sound in full, the encoder's padding included, and
    // without the frame an encoder puts first to describe the file (Xing, Info, VBRI).
    // Free format streams (no bit rate in the header) are refused.
    class mp3_clip {
    public:
        mp3_clip();
        ~mp3_clip();

        // Takes the file's bytes. False, and the clip stays closed, when they hold no MPEG
        // audio frames.
        bool open(std::vector<std::uint8_t> bytes);
        void close();

        bool valid() const;

        std::uint32_t sample_rate() const;
        std::uint32_t channels() const;

        // Length and the place of the next decoded sample, in samples per channel.
        std::uint64_t length() const;
        std::uint64_t position() const;

        std::uint64_t duration_us() const;

        // The next sample decoded is this one (per channel); past the end is the end.
        void seek(const std::uint64_t sample);

        // Appends the next frame's interleaved samples to out. False at the end.
        bool decode(std::vector<std::int16_t> &out);

    private:
        struct state;
        std::unique_ptr<state> state_;
    };
}
