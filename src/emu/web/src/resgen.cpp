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
//
// A visitor who never played a battle alone would have none, so the first
// time the game's main menu runs without kept starts, the page makes them
// the way Arcade Mode does, inside the game's own code: from the main menu's
// update (ShellMenuGameState, vtable slot 4, code offset 0xD9AC) it calls,
// for 2, 3 and 4 players:
//
//   operator new and the constructor of Arcade Mode's game state
//   (QuickMatchGameState, 0xC8D4) with made-up settings {no heroes, -,
//   players}: it creates the Game and loads a random map of
//   data/levels/maps/ in its variant for that many players
//   a list of players (0x315F0, empty) and the ServerBattleLogic (0x3B33C)
//   for that Game, then its start (0x3B444): the hooks above keep the start
//   the battle logic's destructor (vtable slot 1, 0x3B404), and the game's
//   table of current objects (0x87C80) put back as it was before the
//   calls: the battle logic, its battlefield and others enter themselves
//   there (slots 0x23 to 0x45), and a later battle found them freed
//
// Each call returns to the hooked instruction, where the next is set up;
// after the last the registers are put back as they were and the update
// goes on. The game state and its Game are left to the heap (a few KiB).

#include <web/resgen.h>

#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/log.h>
#include <cpu/arm_interface.h>
#include <enhance/enhance.h>
#include <kernel/kernel.h>
#include <kernel/codeseg.h>
#include <kernel/process.h>
#include <system/epoc.h>
#include <vfs/vfs.h>

#include <cstdio>
#include <cstring>
#include <string>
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

        constexpr std::uint32_t MENU_UPDATE = 0xD9AC;     // ShellMenuGameState, vtable slot 4
        constexpr std::uint32_t OPERATOR_NEW = 0x8630E;
        constexpr std::uint32_t ARCADE_STATE = 0xC8D4;    // QuickMatchGameState::QuickMatchGameState(machine, settings)
        constexpr std::uint32_t ARCADE_STATE_SIZE = 0x40;
        constexpr std::uint32_t ARCADE_GAME = 0x1C;       // its Game
        constexpr std::uint32_t ARCADE_LISTENER = 0x14;   // its battle listener
        constexpr std::uint32_t MENU_MACHINE = 0x10;      // the menu state's state machine
        constexpr std::uint32_t PLAYER_LIST = 0x315F0;
        constexpr std::uint32_t LOGIC_NEW = 0x3B33C;      // ServerBattleLogic::ServerBattleLogic(game, players, listener, 0, 0)
        constexpr std::uint32_t LOGIC_SIZE = 0xA8;
        constexpr std::uint32_t LOGIC_DELETE = 0x3B404;   // vtable slot 1
        constexpr std::uint32_t GLOBALS = 0x87C80;        // the game's table of current objects
        constexpr std::uint32_t GLOBAL_SLOTS = 0x48;      // its slots (the highest the game uses is 0x45)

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
            // A file that does not read as whole records (cut short by a tab
            // closed while it was written, or damaged) is dropped and only the
            // new record kept. The lengths are summed in 64 bits: size_t is 32
            // bits here, and a damaged length would wrap around.
            std::size_t start = 0;
            while (all.size() - start > KEEP_BYTES) {
                if (start + 8 > all.size() || le(all, start) != MAGIC) {
                    start = all.size() - record.size();
                    break;
                }
                const std::uint64_t game_end = static_cast<std::uint64_t>(start) + 8 + le(all, start + 4);
                if (game_end + 4 > all.size()) {
                    start = all.size() - record.size();
                    break;
                }
                const std::uint64_t next = game_end + 4 + le(all, static_cast<std::size_t>(game_end));
                if (next > all.size()) {
                    start = all.size() - record.size();
                    break;
                }
                start = static_cast<std::size_t>(next);
            }

            if (std::FILE *out = std::fopen(path.c_str(), "wb")) {
                std::fwrite(all.data() + start, 1, all.size() - start, out);
                std::fclose(out);
            }
        }
    }

    namespace {
        std::string captures_path(system *sys) {
            io_system *io = sys->get_io_system();
            const std::optional<std::u16string> folder = io ? io->get_raw_path(u"C:\\private\\2000AFC4\\online\\") : std::nullopt;
            if (!folder) {
                return "";
            }
            std::string path = common::ucs2_to_utf8(*folder);
            if (!path.empty() && path.back() != '/') {
                path += '/';
            }
            return path + "captures.bin";
        }

        // Making battle starts in the game's own code (see the top): one step
        // a call, for 2, 3 and 4 players.
        enum make_step : int {
            STEP_GLOBALS,
            STEP_NEW_SETTINGS,
            STEP_NEW_STATE,
            STEP_STATE,
            STEP_NEW_PLAYERS,
            STEP_PLAYERS,
            STEP_NEW_LOGIC,
            STEP_LOGIC,
            STEP_START,
            STEP_DELETE,
            STEP_COUNT
        };

        struct maker {
            bool active = false;
            bool done = false;
            std::uint32_t saved[16] = {};
            std::uint32_t saved_cpsr = 0;
            std::uint32_t call_sp = 0;
            std::uint32_t site = 0;
            std::uint32_t base = 0;
            int seats = 2;
            int step = 0;
            std::uint32_t machine = 0, settings = 0, state = 0, players = 0, logic = 0;
            std::uint32_t globals = 0;
            std::uint32_t old_slots[GLOBAL_SLOTS] = {};
        };

        maker the_maker;

        bool has_starts(system *sys) {
            const std::string path = captures_path(sys);
            std::FILE *in = path.empty() ? nullptr : std::fopen(path.c_str(), "rb");
            if (!in) {
                return false;
            }
            std::uint32_t magic = 0;
            const bool any = std::fread(&magic, 4, 1, in) == 1 && magic == MAGIC;
            std::fclose(in);
            return any;
        }

        void issue(kernel::process *pr, arm::core *cpu, maker &m) {
            std::uint32_t offset = 0;
            std::uint32_t args[4] = {};
            switch (m.step) {
            case STEP_GLOBALS: offset = GLOBALS; break;
            case STEP_NEW_SETTINGS: offset = OPERATOR_NEW; args[0] = 12; break;
            case STEP_NEW_STATE: offset = OPERATOR_NEW; args[0] = ARCADE_STATE_SIZE; break;
            case STEP_STATE: offset = ARCADE_STATE; args[0] = m.state; args[1] = m.machine; args[2] = m.settings; break;
            case STEP_NEW_PLAYERS: offset = OPERATOR_NEW; args[0] = 0x14; break;
            case STEP_PLAYERS: offset = PLAYER_LIST; args[0] = m.players; break;
            case STEP_NEW_LOGIC: offset = OPERATOR_NEW; args[0] = LOGIC_SIZE; break;
            case STEP_LOGIC:
                offset = LOGIC_NEW;
                args[0] = m.logic;
                args[1] = word(pr, m.state + ARCADE_GAME);
                args[2] = m.players;
                args[3] = m.state + ARCADE_LISTENER;
                break;
            case STEP_START: offset = LOGIC_START; args[0] = m.logic; break;
            case STEP_DELETE: offset = LOGIC_DELETE; args[0] = m.logic; break;
            default: break;
            }
            // two words on the stack for the constructor's fifth and sixth argument
            put_word(pr, m.call_sp, 0);
            put_word(pr, m.call_sp + 4, 0);
            for (int i = 0; i < 4; i++) {
                cpu->set_reg(i, args[i]);
            }
            cpu->set_sp(m.call_sp);
            cpu->set_lr(m.site | 1);
            cpu->set_cpsr(cpu->get_cpsr() | 0x20); // Thumb
            cpu->set_pc(m.base + offset);
        }

        void finish(arm::core *cpu, maker &m) {
            for (int i = 0; i < 15; i++) {
                cpu->set_reg(i, m.saved[i]);
            }
            cpu->set_cpsr(m.saved_cpsr);
            cpu->set_pc(m.site);
            m.active = false;
            m.done = true;
        }

        void on_menu_update(system *sys, kernel::process *pr, arm::core *cpu) {
            maker &m = the_maker;
            if (!m.active) {
                if (m.done) {
                    return;
                }
                m.done = true; // once a run of the game, whatever happens
                if (has_starts(sys)) {
                    return;
                }
                codeseg_ptr seg = pr->get_codeseg();
                if (!seg) {
                    return;
                }
                for (int i = 0; i < 16; i++) {
                    m.saved[i] = cpu->get_reg(i);
                }
                m.saved_cpsr = cpu->get_cpsr();
                m.base = seg->get_code_run_addr(pr);
                m.site = m.base + MENU_UPDATE;
                m.machine = word(pr, m.saved[0] + MENU_MACHINE);
                m.call_sp = (m.saved[13] - 64) & ~7u;
                m.seats = 2;
                m.step = STEP_GLOBALS;
                m.active = true;
                m.done = false;
                LOG_INFO(FRONTEND_CMDLINE, "Reset Generation: no battle start kept yet, making some");
                issue(pr, cpu, m);
                return;
            }
            if (cpu->get_reg(13) != m.call_sp) {
                return; // the menu's update reached from inside one of the calls
            }
            const std::uint32_t r = cpu->get_reg(0);
            switch (m.step) {
            case STEP_GLOBALS:
                m.globals = r;
                for (std::uint32_t i = 0; r && i < GLOBAL_SLOTS; i++) {
                    m.old_slots[i] = word(pr, r + 4 * i);
                }
                break;
            case STEP_DELETE:
                for (std::uint32_t i = 0; m.globals && i < GLOBAL_SLOTS; i++) {
                    put_word(pr, m.globals + 4 * i, m.old_slots[i]);
                }
                break;
            case STEP_NEW_SETTINGS:
                m.settings = r;
                put_word(pr, r, 0);
                put_word(pr, r + 4, 0);
                put_word(pr, r + 8, static_cast<std::uint32_t>(m.seats));
                break;
            case STEP_NEW_STATE: m.state = r; break;
            case STEP_NEW_PLAYERS: m.players = r; break;
            case STEP_NEW_LOGIC: m.logic = r; break;
            default: break;
            }
            if (((m.step == STEP_GLOBALS) || (m.step == STEP_NEW_SETTINGS) || (m.step == STEP_NEW_STATE) || (m.step == STEP_NEW_PLAYERS) || (m.step == STEP_NEW_LOGIC)) && !r) {
                finish(cpu, m);
                return;
            }
            m.step++;
            if (m.step == STEP_COUNT) {
                m.step = STEP_NEW_SETTINGS;
                if (++m.seats > 4) {
                    LOG_INFO(FRONTEND_CMDLINE, "Reset Generation: battle starts made for 2, 3 and 4 players");
                    finish(cpu, m);
                    return;
                }
            }
            issue(pr, cpu, m);
        }
    }

    void install_resgen_capture(system *sys) {
        enhance::add_native_hook(sys, "resetgeneration.exe", RESGEN_HASH, LOGIC_START, [](kernel::process *pr, arm::core *cpu) {
            const address logic = cpu->get_reg(0);
            put_word(pr, logic + FLAGS, word(pr, logic + FLAGS) | 2);
        });

        enhance::add_native_hook(sys, "resetgeneration.exe", RESGEN_HASH, MENU_UPDATE, [sys](kernel::process *pr, arm::core *cpu) {
            on_menu_update(sys, pr, cpu);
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
