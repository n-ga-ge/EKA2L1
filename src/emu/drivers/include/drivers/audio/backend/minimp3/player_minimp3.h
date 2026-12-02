// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <drivers/audio/backend/minimp3/mp3_clip.h>
#include <drivers/audio/backend/player_shared.h>

namespace eka2l1::drivers {
    // The audio player of builds without FFmpeg, for what such a build can decode: MP3
    // files (and MP3 data in a descriptor), with minimp3. A game's songs kept as files
    // reach it through CMdaAudioPlayerUtility; anything that is no MP3 is refused, which
    // the guest is told as KErrNotSupported, as before.
    //
    // The whole file is read into memory when it is opened. Playing, pausing, repeats,
    // the position and the end of the clip are player_shared's, as for the FFmpeg player.
    struct player_minimp3 : public player_shared {
    private:
        mp3_clip clip_;
        std::vector<std::int16_t> samples_;

        // Takes a file's bytes; `what` names them in the log.
        bool load(std::vector<std::uint8_t> bytes, const std::string &what);

    protected:
        bool is_ready_to_play() override;

    public:
        explicit player_minimp3(audio_driver *driver);
        ~player_minimp3() override;

        bool make_backend_source() override;

        void reset_request() override;
        void get_more_data() override;

        bool open_url(const std::string &url) override;
        bool open_custom(common::rw_stream *stream) override;

        bool set_position_for_custom_format(const std::uint64_t pos_in_us) override;

        bool crop() override;
        bool record() override;

        // The clip plays as it is: there is no encoder to convert it.
        bool set_dest_freq(const std::uint32_t freq) override;
        bool set_dest_channel_count(const std::uint32_t cn) override;
        bool set_dest_encoding(const std::uint32_t enc) override;

        std::uint64_t position() const override;

        std::uint64_t duration() const override {
            return clip_.duration_us();
        }

        player_type get_player_type() const override {
            return player_type_minimp3;
        }
    };
}
