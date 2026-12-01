// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reset Generation (N-Gage 2.0): what an online battle starts from.
//
// RedLynx's server hosted every online battle with the engine's own battle
// logic (ServerBattleLogic, as player 0), which starts a battle by sending
// each player the serialized Game (the level, its rules, the heroes, the
// random seed) and a snapshot of the battlefield. The phone's game has that
// class for the battles it plays alone (Arcade Mode, Story Mode) but never
// hosts an online one, and nothing outside the engine makes the two in its
// formats. So the start of every battle the visitor plays alone is kept:
//
//   at ServerBattleLogic's start (its vtable slot 4, code offset 0x3B444):
//       set bit 1 of the flags word at +0x80, which makes it write its Game
//       into a stream of its own (+0x78)
//   after its first snapshot (offset 0x3B4AE, once it has saved the
//   battlefield into the stream at +0x48, before any player joined):
//       append both to C:\private\2000AFC4\online\captures.bin and clear the
//       bit again
//
// A record of captures.bin is the word "RGTP", the Game's length, the Game
// (the stream's whole buffer: the Game is followed by unused bytes, which
// the reader's parse leaves), the snapshot's length and the snapshot. The
// file keeps the newest records up to 512 KiB. The page reads it when it
// hosts an online battle (shell/arena/resgen.js). The layouts of the Game
// and of the snapshot are restart-generation's (docs/protocol.md there).
//
// The hooks are the enhancement engine's (enhance::add_native_hook): the
// game checks its own code, and a breakpoint written into it made it crash
// while it started.

#include <web/resgen.h>

#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/log.h>
#include <cpu/arm_interface.h>
#include <enhance/enhance.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <system/epoc.h>
#include <vfs/vfs.h>

#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

namespace eka2l1::web {
    namespace {
        constexpr std::uint32_t RESGEN_HASH = 0x1B6D4F54;
        constexpr std::uint32_t LOGIC_START = 0x3B444;
        constexpr std::uint32_t AFTER_FIRST_SNAPSHOT = 0x3B4AE;
        constexpr std::uint32_t FLAGS = 0x80;
        constexpr std::uint32_t GAME_STREAM = 0x78;
        constexpr std::uint32_t SNAPSHOT_STREAM = 0x48;
        constexpr std::uint32_t KEEP_BYTES = 512 * 1024;
        constexpr std::uint32_t MAGIC = 0x50544752; // "RGTP"

        bool read_guest(kernel::process *pr, const address at, void *out, const std::size_t size) {
            // Byte by byte through the page table: a heap buffer may cross pages.
            auto *bytes = static_cast<std::uint8_t *>(out);
            for (std::size_t i = 0; i < size; i++) {
                const auto *p = static_cast<const std::uint8_t *>(pr->get_ptr_on_addr_space(at + static_cast<address>(i)));
                if (!p) {
                    return false;
                }
                bytes[i] = *p;
            }
            return true;
        }

        std::uint32_t word(kernel::process *pr, const address at) {
            std::uint32_t value = 0;
            return read_guest(pr, at, &value, 4) ? value : 0;
        }

        void put_word(kernel::process *pr, const address at, const std::uint32_t value) {
            if (auto *p = static_cast<std::uint32_t *>(pr->get_ptr_on_addr_space(at))) {
                std::memcpy(p, &value, 4);
            }
        }

        std::uint32_t le(const std::vector<std::uint8_t> &bytes, const std::size_t at) {
            return bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) | (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
        }

        void keep(system *sys, const std::vector<std::uint8_t> &record) {
            io_system *io = sys->get_io_system();
            const std::optional<std::u16string> folder = io ? io->get_raw_path(u"C:\\private\\2000AFC4\\online\\") : std::nullopt;
            if (!folder) {
                return;
            }
            std::string path = common::ucs2_to_utf8(*folder);
            common::create_directories(path);
            if (!path.empty() && path.back() != '/') {
                path += '/';
            }
            path += "captures.bin";

            std::vector<std::uint8_t> all;
            if (std::FILE *in = std::fopen(path.c_str(), "rb")) {
                std::uint8_t chunk[4096];
                for (std::size_t got; (got = std::fread(chunk, 1, sizeof(chunk), in)) > 0;) {
                    all.insert(all.end(), chunk, chunk + got);
                }
                std::fclose(in);
            }
            all.insert(all.end(), record.begin(), record.end());

            // Leave out the oldest whole records past the limit.
            std::size_t start = 0;
            while (all.size() - start > KEEP_BYTES) {
                const std::size_t game_end = start + 8 + le(all, start + 4);
                if (le(all, start) != MAGIC || game_end + 4 > all.size()) {
                    start = all.size() - record.size();
                    break;
                }
                start = game_end + 4 + le(all, game_end);
            }

            if (std::FILE *out = std::fopen(path.c_str(), "wb")) {
                std::fwrite(all.data() + start, 1, all.size() - start, out);
                std::fclose(out);
            }
        }
    }

    void install_resgen_capture(system *sys) {
        enhance::add_native_hook(sys, "resetgeneration.exe", RESGEN_HASH, LOGIC_START, [](kernel::process *pr, arm::core *cpu) {
            const address logic = cpu->get_reg(0);
            put_word(pr, logic + FLAGS, word(pr, logic + FLAGS) | 2);
        });

        enhance::add_native_hook(sys, "resetgeneration.exe", RESGEN_HASH, AFTER_FIRST_SNAPSHOT, [sys](kernel::process *pr, arm::core *cpu) {
            const address logic = cpu->get_reg(4);
            put_word(pr, logic + FLAGS, word(pr, logic + FLAGS) & ~2u);

            // A MemoryStream: +8 its capacity, +0xC its buffer.
            const address game_stream = word(pr, logic + GAME_STREAM);
            const address snapshot = word(pr, logic + SNAPSHOT_STREAM + 0xC);
            if (!game_stream || !snapshot || word(pr, snapshot) != 0xDEADBEEF) {
                LOG_WARN(FRONTEND_CMDLINE, "Reset Generation: no battle start where it was expected");
                return;
            }
            const std::uint32_t game_size = std::min<std::uint32_t>(word(pr, game_stream + 8), 256 * 1024);
            const address game = word(pr, game_stream + 0xC);

            // 0xDEADBEEF, three sections each after its size, two bytes and a word.
            std::uint32_t snapshot_size = 4;
            for (int i = 0; i < 3; i++) {
                const std::uint32_t section = word(pr, snapshot + snapshot_size);
                if (section > 256 * 1024) {
                    return;
                }
                snapshot_size += 4 + section;
            }
            snapshot_size += 6;

            std::vector<std::uint8_t> record(16 + game_size + snapshot_size);
            const std::uint32_t head[2] = { MAGIC, game_size };
            std::memcpy(record.data(), head, 8);
            const std::uint32_t snap_head = snapshot_size;
            if (!read_guest(pr, game, record.data() + 8, game_size)) {
                return;
            }
            std::memcpy(record.data() + 8 + game_size, &snap_head, 4);
            if (!read_guest(pr, snapshot, record.data() + 12 + game_size, snapshot_size)) {
                return;
            }
            record.resize(12 + game_size + snapshot_size);
            keep(sys, record);
            LOG_INFO(FRONTEND_CMDLINE, "Reset Generation: kept a battle's start ({} bytes of Game stream, {} of snapshot)", game_size, snapshot_size);
        });
    }
}
