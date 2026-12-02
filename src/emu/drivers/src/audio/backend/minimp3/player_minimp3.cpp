// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <drivers/audio/backend/minimp3/player_minimp3.h>

#include <common/buffer.h>
#include <common/log.h>
#include <common/platform.h>

#if EKA2L1_PLATFORM(WEB)
#include <common/webdiag/audio.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstring>

namespace eka2l1::drivers {
    // A song of a few minutes is some megabytes; nothing a game plays comes near this.
    static constexpr std::uint64_t MAX_CLIP_BYTES = 256 * 1024 * 1024;

    // A game may open a sound of another format for every effect it plays, and each log
    // line costs: the first few refusals are logged, all are counted.
    static constexpr std::uint32_t MAX_REFUSALS_LOGGED = 8;
    static std::atomic<std::uint32_t> refusals_logged{ 0 };

    player_minimp3::player_minimp3(audio_driver *driver)
        : player_shared(driver) {
        freq_ = 0;
        channels_ = 0;
        encoding_ = 0;
        format_ = 0;
    }

    player_minimp3::~player_minimp3() {
        // The mixer must be out of the data callback before the clip goes.
        stop();
    }

    bool player_minimp3::load(std::vector<std::uint8_t> bytes, const std::string &what) {
        const std::size_t size = bytes.size();
        std::uint8_t head[4] = {};
        if (size) {
            std::memcpy(head, bytes.data(), std::min<std::size_t>(size, sizeof(head)));
        }

        if (!clip_.open(std::move(bytes))) {
            if (refusals_logged.fetch_add(1, std::memory_order_relaxed) < MAX_REFUSALS_LOGGED) {
                LOG_WARN(DRIVER_AUD, "{} ({} bytes, starting {:02X} {:02X} {:02X} {:02X}) is no MP3: without FFmpeg the audio "
                                     "player plays MP3 only",
                    what, size, head[0], head[1], head[2], head[3]);
            }
#if EKA2L1_PLATFORM(WEB)
            webdiag::audio.clips_refused.fetch_add(1, std::memory_order_relaxed);
#endif
            return false;
        }

        freq_ = clip_.sample_rate();
        channels_ = clip_.channels();

        LOG_INFO(DRIVER_AUD, "MP3 clip {}: {} Hz, {} channel(s), {} ms", what, freq_, channels_, clip_.duration_us() / 1000);
#if EKA2L1_PLATFORM(WEB)
        webdiag::audio.clips_opened.fetch_add(1, std::memory_order_relaxed);
        webdiag::audio.clip_duration_us.store(clip_.duration_us(), std::memory_order_relaxed);
        webdiag::audio.clip_decoded_us.store(0, std::memory_order_relaxed);
#endif
        return true;
    }

    bool player_minimp3::open_url(const std::string &url) {
        if (!stop()) {
            return false;
        }

        const std::lock_guard<std::mutex> guard(lock_);
        flags_ &= ~1;
        clip_.close();
        url_ = url;

        // A path of the host, as the caller resolved it. Anything else (a network address)
        // does not open as a file and is refused.
        common::ro_std_file_stream file(url, true);
        if (!file.valid()) {
            LOG_WARN(DRIVER_AUD, "The audio player cannot open {}", url);
            return false;
        }

        const std::uint64_t size = file.size();
        if (size > MAX_CLIP_BYTES) {
            LOG_WARN(DRIVER_AUD, "{} is too large for the audio player ({} bytes)", url, size);
            return false;
        }

        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        bytes.resize(static_cast<std::size_t>(file.read(bytes.data(), bytes.size())));

        return load(std::move(bytes), url);
    }

    bool player_minimp3::open_custom(common::rw_stream *stream) {
        if (!stop()) {
            return false;
        }

        const std::lock_guard<std::mutex> guard(lock_);
        flags_ &= ~1;
        clip_.close();
        url_.clear();

        // The guest's descriptor may change or go once this returns: keep a copy.
        stream->seek(0, common::seek_where::beg);

        std::vector<std::uint8_t> bytes;
        std::uint8_t chunk[16384];

        while (bytes.size() < MAX_CLIP_BYTES) {
            const std::uint64_t got = stream->read(chunk, sizeof(chunk));
            if (!got) {
                break;
            }

            bytes.insert(bytes.end(), chunk, chunk + got);
        }

        return load(std::move(bytes), "a descriptor");
    }

    bool player_minimp3::make_backend_source() {
        return clip_.valid();
    }

    bool player_minimp3::is_ready_to_play() {
        return clip_.valid();
    }

    void player_minimp3::reset_request() {
        clip_.seek(0);
    }

    bool player_minimp3::set_position_for_custom_format(const std::uint64_t pos_in_us) {
        if (!clip_.valid()) {
            return true;
        }

        clip_.seek(pos_in_us * clip_.sample_rate() / 1000000ULL);
        return true;
    }

    void player_minimp3::get_more_data() {
        samples_.clear();

        if (!clip_.decode(samples_)) {
            flags_ |= 1;
            return;
        }

        // After a repeat the silence between the two rounds is still waiting in data_.
        std::size_t base = 0;
        if (use_push_new_data_) {
            base = data_.size();
            use_push_new_data_ = false;
        }

        const std::size_t bytes = samples_.size() * sizeof(std::int16_t);
        data_.resize(base + bytes);
        if (bytes) {
            std::memcpy(data_.data() + base, samples_.data(), bytes);
        }
        data_pointer_ = base;

#if EKA2L1_PLATFORM(WEB)
        webdiag::audio.clip_decoded_us.store(clip_.position() * 1000000ULL / clip_.sample_rate(), std::memory_order_relaxed);
#endif
    }

    std::uint64_t player_minimp3::position() const {
        const std::uint64_t now = player_shared::position();
#if EKA2L1_PLATFORM(WEB)
        webdiag::audio.clip_position_us.store(now, std::memory_order_relaxed);
        webdiag::audio.clip_position_reads.fetch_add(1, std::memory_order_relaxed);
#endif
        return now;
    }

    bool player_minimp3::crop() {
        LOG_ERROR(DRIVER_AUD, "Crop audio operation unsupported in the minimp3 backend");
        return false;
    }

    bool player_minimp3::record() {
        LOG_ERROR(DRIVER_AUD, "Record audio operation unsupported in the minimp3 backend");
        return false;
    }

    bool player_minimp3::set_dest_freq(const std::uint32_t) {
        return false;
    }

    bool player_minimp3::set_dest_channel_count(const std::uint32_t) {
        return false;
    }

    bool player_minimp3::set_dest_encoding(const std::uint32_t) {
        return false;
    }
}
