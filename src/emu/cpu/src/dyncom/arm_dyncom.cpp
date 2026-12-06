/*
 * Copyright (c) 2021 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <algorithm>
#include <iterator>
#include <cpu/dyncom/arm_dyncom.h>
#include <cpu/dyncom/arm_dyncom_interpreter.h>
#include <cpu/dyncom/arm_dyncom_trans.h>

#include <common/log.h>
#include <common/platform.h>

#if EKA2L1_PLATFORM(WEB)
#include <common/webdiag/speed.h>
#endif

#if EKA2L1_DYNCOM_WASMJIT
#include <cpu/dyncom/wasmjit/wasmjit.h>
#endif

namespace eka2l1::arm {
    dyncom_core::dyncom_core(arm::exclusive_monitor *monitor, const std::size_t page_bits)
        : monitor_(monitor)
        , state_(nullptr)
        , ticks_executed_(0)
        , mem_cache_(page_bits)
        , watch_cache_(page_bits) {
        state_ = std::make_unique<ARMul_State>(this, USER32MODE);
#if EKA2L1_PLATFORM(WEB)
        // The clock's cost is measured now, not in the guest's first call.
        webdiag::speed_clock_cost_ns();
#endif
        // Cache the data TLB on the state so the inline memory accessors can hit
        // it without needing the full dyncom_core definition in armstate.h.
        state_->mem_cache_ = &mem_cache_;
    }

    dyncom_core::~dyncom_core() {
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::destroy(state_.get());
#endif
    }

    void dyncom_core::run(const std::uint32_t instruction_count) {
        apply_pending_hooks();
#if EKA2L1_DYNCOM_WASMJIT
        run_thread_.store(std::this_thread::get_id(), std::memory_order_relaxed);
        apply_pending_code_changes();
#endif
        ticks_executed_ = 0;
        state_->NumInstrsToExecute = instruction_count;

#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::slice_begin(state_.get());
#endif
        // The store watch begins and ends here, between two runs, where no
        // code is under way. A watched run is the interpreter's alone (the
        // recompiler is off for it, as it is for a single step, and so are
        // the stand-ins: standin::run), short, and has the empty cache, so
        // that each of its accesses comes by ARMul_State's slow path, which
        // serves it from the real cache as the inline accessors would. The
        // cache is put back before anything else can look at it: the
        // recompiler keeps addresses in the real one.
        if (watch_wanted_ != state_->store_watch) {
            state_->store_watch = watch_wanted_;
            state_->ForgetWatchedStores();
        }
        const bool watched = state_->store_watch;
        if (watched) {
            static constexpr std::uint32_t WATCHED_RUN_MOST = 1 << 15;
            state_->NumInstrsToExecute = (std::min)(instruction_count, WATCHED_RUN_MOST);
            state_->mem_cache_ = &watch_cache_;
#if EKA2L1_DYNCOM_WASMJIT
            state_->jit = nullptr;
#endif
        }
#if EKA2L1_PLATFORM(WEB)
        webdiag::speed.interpreting.store(1, std::memory_order_relaxed);
#endif
        InterpreterMainLoop(state_.get(), ticks_executed_);
        if (watched) {
            state_->mem_cache_ = &mem_cache_;
        }
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::slice_end(state_.get());
#endif
#if EKA2L1_PLATFORM(WEB)
        webdiag::speed.interpreting.store(0, std::memory_order_relaxed);
        webdiag::speed.cache_bytes.store(state_->trans_cache_buf_top, std::memory_order_relaxed);
#endif
    }

    void dyncom_core::stop() {
        state_->NumInstrsToExecute = 0;
    }

    void dyncom_core::step() {
        apply_pending_hooks();
#if EKA2L1_DYNCOM_WASMJIT
        run_thread_.store(std::this_thread::get_id(), std::memory_order_relaxed);
        apply_pending_code_changes();
#endif
        ticks_executed_ = 0;
        state_->NumInstrsToExecute = 1;

#if EKA2L1_DYNCOM_WASMJIT
        // A single step is the interpreter's.
        state_->jit = nullptr;
#endif
        // ... and is not watched: what it stores is not known.
        if (state_->store_watch) {
            state_->store_watch_lost = true;
        }
#if EKA2L1_PLATFORM(WEB)
        webdiag::speed.interpreting.store(1, std::memory_order_relaxed);
#endif
        InterpreterMainLoop(state_.get(), ticks_executed_);
#if EKA2L1_PLATFORM(WEB)
        webdiag::speed.interpreting.store(0, std::memory_order_relaxed);
#endif
    }

    std::uint32_t dyncom_core::get_reg(size_t idx) {
        return state_->Reg[idx];
    }

    std::uint32_t dyncom_core::get_sp() {
        return state_->Reg[13];
    }

    uint32_t dyncom_core::get_pc() {
        return state_->Reg[15];
    }

    uint32_t dyncom_core::get_vfp(size_t idx) {
        return state_->ExtReg[idx];
    }

    void dyncom_core::set_reg(size_t idx, uint32_t val) {
        state_->Reg[idx] = val;
    }

    void dyncom_core::set_pc(uint32_t val) {
        state_->Reg[15] = val;
    }

    void dyncom_core::set_sp(uint32_t val) {
        state_->Reg[13] = val;
    }

    void dyncom_core::set_lr(uint32_t val) {
        state_->Reg[14] = val;
    }

    void dyncom_core::set_vfp(size_t idx, uint32_t val) {
        state_->ExtReg[idx] = val;
    }

    uint32_t dyncom_core::get_cpsr() {
        return state_->Cpsr;
    }

    uint32_t dyncom_core::get_fpscr() {
        return state_->VFP[1];
    }

    uint32_t dyncom_core::get_lr() {
        return state_->Reg[14];
    }

    void dyncom_core::set_cpsr(uint32_t val) {
        state_->Cpsr = val;
    }

    void dyncom_core::set_fpscr(uint32_t val) {
        state_->VFP[1] = val;
    }

    bool dyncom_core::is_thumb_mode() {
        return get_cpsr() & 0x20;
    }

    bool dyncom_core::watch_stores(const bool on) {
        watch_wanted_ = on;
        return true;
    }

    bool dyncom_core::watching_stores() {
        return state_->store_watch;
    }

    void dyncom_core::note_store(const std::uint32_t address, const std::uint32_t size) {
        if (state_->store_watch) {
            state_->NoteWatchedStore(address, size);
        }
    }

    bool dyncom_core::stores_changed(const bool again, changed_word *first) {
        std::uint32_t found[3] = { 0, 0, 0 };
        const bool changed = state_->WatchedStoresChanged(first ? found : nullptr);
        if (first) {
            first->address = found[0];
            first->was = found[1];
            first->now = found[2];
        }
        if (again) {
            state_->ForgetWatchedStores();
        }
        return changed;
    }

    void dyncom_core::save_context(thread_context &ctx) {
        ctx.cpsr = state_->Cpsr;

        for (uint8_t i = 0; i < 16; i++) {
            ctx.cpu_registers[i] = get_reg(i);
        }

        for (std::uint8_t i = 0; i < 64; i++) {
            ctx.fpu_registers[i] = state_->ExtReg[i];
        }

        ctx.fpscr = state_->VFP[1];
        ctx.uprw = state_->CP15[CP15_THREAD_UPRW];
    }

    void dyncom_core::load_context(const thread_context &ctx) {
        // When the scheduler drives asids (primary core), translated blocks are
        // tagged per address space and stay valid across thread/process switches,
        // so there is no need to wipe the cache here. Only the fallback-embedded
        // interpreter, which never receives an asid, still clears eagerly.
        if (!asid_instruction_cache_) {
            clear_instruction_cache();
        }

        for (uint8_t i = 0; i < 16; i++) {
            state_->Reg[i] = ctx.cpu_registers[i];
        }

        for (std::uint8_t i = 0; i < 64; i++) {
            state_->ExtReg[i] = ctx.fpu_registers[i];
        }

        set_cpsr(ctx.cpsr);
        state_->CP15[CP15_THREAD_UPRW] = ctx.uprw;

        state_->VFP[1] = ctx.fpscr;
    }

    void dyncom_core::set_tlb_page(address vaddr, std::uint8_t *ptr, prot protection) {
        mem_cache_.add(vaddr, ptr, protection);
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::page_added(state_.get(), vaddr);
#endif
    }

    void dyncom_core::dirty_tlb_page(address addr) {
        mem_cache_.make_dirty(addr);
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::page_dropped(state_.get(), addr);
#endif
    }

    void dyncom_core::flush_tlb() {
        mem_cache_.flush();
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::pages_dropped(state_.get());
#endif
    }

#if EKA2L1_DYNCOM_WASMJIT
    bool dyncom_core::defer_code_change(const address addr, const std::size_t size, const bool all) {
        const std::thread::id runner = run_thread_.load(std::memory_order_relaxed);
        if (runner == std::thread::id() || runner == std::this_thread::get_id()) {
            return false;
        }
        const std::lock_guard<std::mutex> guard(imb_lock_);
        if (all) {
            imb_all_wanted_ = true;
            imb_wanted_.clear();
        } else if (!imb_all_wanted_) {
            imb_wanted_.emplace_back(addr, size);
        }
        imb_pending_ = true;
        return true;
    }

    void dyncom_core::apply_pending_code_changes() {
        if (!imb_pending_.load(std::memory_order_relaxed)) {
            return;
        }
        std::vector<std::pair<address, std::size_t>> ranges;
        bool all = false;
        {
            const std::lock_guard<std::mutex> guard(imb_lock_);
            ranges.swap(imb_wanted_);
            all = imb_all_wanted_;
            imb_all_wanted_ = false;
            imb_pending_ = false;
        }
        if (all) {
            clear_instruction_cache();
            return;
        }
        for (const auto &[addr, size] : ranges) {
            imb_range(addr, size);
        }
    }
#endif

    void dyncom_core::clear_instruction_cache() {
#if EKA2L1_DYNCOM_WASMJIT
        if (defer_code_change(0, 0, true)) {
            return;
        }
#endif
#if EKA2L1_PLATFORM(WEB)
        webdiag::speed.cache_clears.fetch_add(1, std::memory_order_relaxed);
#endif
        state_->forget_all_blocks();
    }

    void dyncom_core::imb_range(address addr, std::size_t size) {
#if EKA2L1_DYNCOM_WASMJIT
        if (defer_code_change(addr, size, false)) {
            return;
        }
        // A range forgets the blocks that start in its pages and in
        // the page before (a block may run one instruction into the next
        // page), and the compiled code made from those pages; the rest stays.
        // A game that writes code for itself (Crash Nitro Kart) or has a
        // breakpoint patched in at every hit (Warhammer 40,000) would
        // otherwise have everything translated anew a few hundred times a
        // second, and nothing compiled at all.
        //
        // That holds for a range of any size (settings::forget_most): when a
        // process ends, its code chunk goes, megabytes of it, and until
        // December 2026 that threw away the translations of every other
        // process too, a phone's whole start among them (100,000 blocks
        // translated a second time while an N-Gage 2.0 game loaded).
        if (size && size <= wasmjit::tune().forget_most) {
            const std::uint64_t end = std::min<std::uint64_t>(static_cast<std::uint64_t>(addr) + size, 1ULL << 32);
            const std::uint32_t last = static_cast<std::uint32_t>((end - 1) >> 12);
            const std::uint32_t first = (addr >> 12) ? (addr >> 12) - 1 : 0;
            if (!wasmjit::forget_code(state_.get(), addr, end - addr)) {
                // Its functions all go at the next generation; the blocks
                // kept here would point at them (Pro Series Golf's breakpoint,
                // written back each time its process is switched in, crashed
                // the page with "null function").
                clear_instruction_cache();
                return;
            }
            const auto forget_page = [this](const std::vector<std::uint64_t> &keys) {
                for (const std::uint64_t key : keys) {
                    state_->instruction_cache.erase(key);
                }
            };
            if (static_cast<std::uint64_t>(last - first) < state_->blocks_by_page.size()) {
                for (std::uint32_t page = first;; page++) {
                    const auto it = state_->blocks_by_page.find(page);
                    if (it != state_->blocks_by_page.end()) {
                        forget_page(it->second);
                        state_->blocks_by_page.erase(it);
                    }
                    if (page == last) {
                        break;
                    }
                }
            } else {
                // More pages in the range than pages with blocks.
                for (auto it = state_->blocks_by_page.begin(); it != state_->blocks_by_page.end();) {
                    if (it->first < first || it->first > last) {
                        ++it;
                        continue;
                    }
                    forget_page(it->second);
                    it = state_->blocks_by_page.erase(it);
                }
            }
            // The quick table and the links between blocks point at blocks
            // that are gone: they go too (by the generation, which also tells
            // the recompiler, whose forget_code has expected it).
            state_->flush_block_l1_cache();
            return;
        }
#endif
        clear_instruction_cache();
    }

    bool dyncom_core::set_hooks(const std::vector<address> &addresses) {
        std::vector<std::uint32_t> sorted;
        sorted.reserve(addresses.size());
        for (const address addr : addresses) {
            sorted.push_back(addr & ~1U);
        }
        std::sort(sorted.begin(), sorted.end());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

        // Any thread may ask; the list is swapped in by the thread that runs
        // the core, between two quanta, because that needs the translated
        // blocks thrown away.
        const std::lock_guard<std::mutex> guard(hooks_lock_);
        hooks_wanted_ = std::move(sorted);
        hooks_pending_ = true;
        return true;
    }

    void dyncom_core::apply_pending_hooks() {
        if (!hooks_pending_.load(std::memory_order_relaxed)) {
            return;
        }

        const std::lock_guard<std::mutex> guard(hooks_lock_);
        hooks_pending_ = false;

        if (hooks_wanted_ != state_->hook_addrs) {
#if EKA2L1_DYNCOM_WASMJIT
            // A hook is an instruction of the interpreter's in front of the
            // hooked one, and the place a compiled region ends at: only what
            // was translated from the addresses that came or went has to
            // go. (Everything went, until December 2026: the one hook the
            // browser build places in a library of the phone's ROM when an
            // N-Gage 2.0 game starts cost the phone's whole start, 100,000
            // blocks and every compiled function.)
            constexpr std::size_t HOOKS_MOST = 64;
            std::vector<std::uint32_t> changed;
            std::set_symmetric_difference(hooks_wanted_.begin(), hooks_wanted_.end(), state_->hook_addrs.begin(), state_->hook_addrs.end(),
                std::back_inserter(changed));
            state_->hook_addrs = hooks_wanted_;
            if (changed.size() <= HOOKS_MOST && wasmjit::tune().forget_most >= 4) {
                for (const std::uint32_t addr : changed) {
                    imb_range(addr, 4);
                }
                return;
            }
#else
            state_->hook_addrs = hooks_wanted_;
#endif
            clear_instruction_cache();
        }
    }

    void dyncom_core::set_asid(const std::uint32_t asid) {
        state_->instruction_cache_asid = asid;
        asid_instruction_cache_ = true;
    }

    void dyncom_core::set_shared_ranges(const std::vector<std::pair<address, address>> &ranges) {
#if EKA2L1_DYNCOM_WASMJIT
        for (std::size_t i = 0; i < 2; i++) {
            state_->shared_first[i] = i < ranges.size() ? ranges[i].first : 1;
            state_->shared_last[i] = i < ranges.size() ? ranges[i].second : 0;
        }
#else
        (void)ranges;
#endif
    }

    std::uint32_t dyncom_core::get_num_instruction_executed() {
        return ticks_executed_;
    }

#if defined(EKA2L1_DYNCOM_DIFFTEST)
    void dyncom_core::restart_translations_for_test() {
        state_->forget_all_blocks();
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::translations_restarted(state_.get());
#endif
    }

    void dyncom_core::reset_state_for_test() {
        ARMul_State &s = *state_;
        s.Reset();

        s.Reg.fill(0);
        s.Reg_usr.fill(0);
        s.Reg_svc.fill(0);
        s.Reg_abort.fill(0);
        s.Reg_undef.fill(0);
        s.Reg_irq.fill(0);
        s.Reg_firq.fill(0);
        s.Spsr.fill(0);
        s.ExtReg.fill(0);

        s.Cpsr = USER32MODE;
        s.Spsr_copy = 0;
        s.Mode = USER32MODE;
        s.Bank = USERBANK;
        s.NFlag = s.ZFlag = s.CFlag = s.VFlag = s.IFFlags = 0;
        s.TFlag = 0;
        s.shifter_carry_out = 0;
        s.NumInstrsToExecute = 0;

        clear_instruction_cache();
        mem_cache_.flush();
#if EKA2L1_DYNCOM_WASMJIT
        wasmjit::pages_dropped(state_.get());
#endif
    }
#endif
}