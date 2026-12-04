/*
 * \brief  CPU driver for core
 * \author Stefan Kalkowski
 * \date   2019-05-10
 */

/*
 * Copyright (C) 2019 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _CORE__SPEC__ARM_V8__CPU_H_
#define _CORE__SPEC__ARM_V8__CPU_H_

/* base includes */
#include <util/register.h>
#include <cpu/cpu_state.h>

/* base internal includes */
#include <base/internal/align_at.h>

/* core includes */
#include <types.h>
#include <kernel/core_interface.h>

/* base-hw internal includes */
#include <hw/spec/arm_64/cpu.h>
#include <hw/spec/arm/lpae.h>

namespace Kernel { struct Thread_fault; }


namespace Board {
	using namespace Genode;
	using uint128_t = __uint128_t;

	static constexpr size_t MAX_PD_COUNT = 1<<16;

	struct Cpu;
}


struct Board::Cpu : Hw::Arm_64_cpu
{
	Id const _id;

	enum Exception_entry {
		SYNC_LEVEL_EL1          = 0x000,
		IRQ_LEVEL_EL1           = 0x080,
		FIQ_LEVEL_EL1           = 0x100,
		SERR_LEVEL_EL1          = 0x180,
		SYNC_LEVEL_EL1_EXC_MODE = 0x200,
		IRQ_LEVEL_EL1_EXC_MODE  = 0x280,
		FIQ_LEVEL_EL1_EXC_MODE  = 0x300,
		SERR_LEVEL_EL1_EXC_MODE = 0x380,
		SYNC_LEVEL_EL0          = 0x400,
		IRQ_LEVEL_EL0           = 0x480,
		FIQ_LEVEL_EL0           = 0x500,
		SERR_LEVEL_EL0          = 0x580,
		AARCH32_SYNC_LEVEL_EL0  = 0x600,
		AARCH32_IRQ_LEVEL_EL0   = 0x680,
		AARCH32_FIQ_LEVEL_EL0   = 0x700,
		AARCH32_SERR_LEVEL_EL0  = 0x780,
		RESET                   = 0x800
	};

	struct alignas(16) Context : Cpu_state
	{
		uint64_t  pstate { };
		uint64_t  mdscr_el1 { };
		uint64_t  exception_type { RESET };

		/* SIMD & FP registers */
		uint64_t  fpsr { };
		uint128_t q[32];
		uint64_t  fpcr { };

		Context(bool privileged, Cpu &);

		void print(Output &output) const;

		void for_each_return_address(Const_byte_range_ptr const &stack,
		                             auto const &fn)
		{
			void **fp = (void**)r[29];
			while (stack.contains(fp) && stack.contains(fp + 1) && fp[1]) {
				fn(fp + 1);
				fp = (void **) fp[0];
			}
		}
	};

	struct Mmu_context
	{
		Ttbr::access_t ttbr;

		Mmu_context(addr_t page_table_base, addr_t id);

		uint16_t id() { return Ttbr::Asid::get(ttbr) & 0xffff; }
	};

	bool active(Mmu_context &);
	void switch_to(Mmu_context &);

	static void mmu_fault(Cpu_state &, Kernel::Thread_fault &);

	static void single_step(Context &regs, bool on)
	{
		Cpu::Spsr::Ss::set(regs.pstate, on ? 1 : 0);
		Cpu::Mdscr::Ss::set(regs.mdscr_el1, on ? 1 : 0);
	};

	/**
	 * Return kernel name of the executing CPU
	 */
	static Id executing_id() { return Cpu::current_core_id(); }

	static size_t cache_line_size();
	static void clear_memory_region(addr_t const addr,
	                                size_t const size,
	                                bool changed_cache_properties);

	static void cache_coherent_region(addr_t const addr,
	                                  size_t const size);
	static void cache_clean_invalidate_data_region(addr_t const addr,
	                                               size_t const size);
	static void cache_invalidate_data_region(addr_t const addr,
	                                         size_t const size);

	Kernel::Sys_reg_access_result user_msr_read(addr_t const, addr_t &) {
		return Kernel::Sys_reg_access_result::FAILED; }
	Kernel::Sys_reg_access_result user_msr_write(addr_t const, addr_t) {
		return Kernel::Sys_reg_access_result::FAILED; }

	Cpu(Kernel::Pd&);

	bool rear(Cpu &other) const;

	void print(Output &output) const;
};

#endif /* _CORE__SPEC__ARM_V8__CPU_H_ */
