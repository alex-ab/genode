/*
 * \brief  x86_64 CPU driver for core
 * \author Adrian-Ken Rueegsegger
 * \author Martin stein
 * \author Reto Buerki
 * \author Stefan Kalkowski
 * \date   2015-02-06
 */

/*
 * Copyright (C) 2015-2017 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _CORE__SPEC__X86_64__CPU_H_
#define _CORE__SPEC__X86_64__CPU_H_

/* base includes */
#include <util/mmio.h>
#include <util/register.h>
#include <cpu/cpu_state.h>
#include <cpu/vcpu_state.h>
#include <base/internal/align_at.h>

/* base internal includes */
#include <base/internal/align_at.h>

/* core includes */
#include <types.h>
#include <hw/spec/x86_64/page_table.h>
#include <hw/spec/x86_64/cpu.h>
#include <kernel/core_interface.h>
#include <spec/x86_64/svm.h>
#include <spec/x86_64/vmx.h>

namespace Kernel { struct Thread_fault; }


namespace Board {
	using namespace Genode;

	static constexpr size_t MAX_PD_COUNT = 4096; /* 12-bits in CR3 */

	class Cpu;
	struct Vcpu_context;
}


class Board::Cpu : public Hw::X86_64_cpu
{
	protected:

		friend class Vcpu_context;

		static constexpr size_t VT_BUF_SIZE =
			max(sizeof(Vmx_host_cpu_state), sizeof(Svm_host_cpu_state));

		/*
		 * Page-aligned, protocol-independent host buffer
		 * needs to be at the very beginning of the cpu object to
		 * ensure alignment
		 */
		uint8_t _vt_host_buf[VT_BUF_SIZE] = { 0 };

		enum class Vt_support {
			VMX, SVM, NONE
		} _vt_support { Vt_support::NONE };

		List<List_element<Vcpu_context>> _vcpu_context_list { };

		Id const _id;

	public:

		/**
		 * Task State Segment (TSS)
		 *
		 * See Intel SDM Vol. 3A, section 7.7
		 */
		struct alignas(8) Tss
		{
			uint32_t reserved0;
			uint64_t rsp[3];       /* pl0-3 stack pointer */
			uint64_t reserved1;
			uint64_t ist[7];       /* irq stack pointer   */
			uint64_t reserved2;

			static void init();
		}  __attribute__((packed)) tss { };


		/**
		 * Interrupt Descriptor Table (IDT)
		 *
		 * See Intel SDM Vol. 3A, section 6.10
		 */
		struct Idt { static void init(); };


		/**
		 * Global Descriptor Table (GDT)
		 * See Intel SDM Vol. 3A, section 3.5.1
		 */
		struct alignas(8) Gdt
		{
			uint64_t null_desc         = 0;
			uint64_t sys_cs_64bit_desc = 0x20980000000000;
			uint64_t sys_ds_64bit_desc = 0x20930000000000;
			uint64_t usr_cs_64bit_desc = 0x20f80000000000;
			uint64_t usr_ds_64bit_desc = 0x20f30000000000;
			uint64_t tss_desc[2];

			void init(addr_t tss_addr);
		} __attribute__((packed)) gdt { };

		static constexpr size_t TOPOLOGY_MAX = (size_t)Domain_type::MAX;
		uint32_t topology[TOPOLOGY_MAX] = { 0 };

		Cpuid_0   cpuid_0   {};
		Cpuid_1   cpuid_1   { cpuid_0.max_leaf() };
		Cpuid_6   cpuid_6   { cpuid_0.max_leaf() };
		Cpuid_d_0 cpuid_d_0 { cpuid_0.max_leaf() };
		Cpuid_d_1 cpuid_d_1 { cpuid_0.max_leaf() };
		Cpuid_1a  cpuid_1a  { cpuid_0.max_leaf() };

		enum class Xstate_support
		{
			LEGACY, XSAVE, XSAVEOPT, XSAVES
		};

		Xstate_support xstate_support { Xstate_support::LEGACY };

		Xcr0::access_t xcr0 { 0 };

		uint64_t tsc { 0 };

		Hw::Suspend_type suspend { };

		struct alignas(64) Fpu_context
		{
			static constexpr size_t SIZE =
				sizeof(Genode::Vcpu_state::Fpu::State);

			/*
			 * Data saved/restored by related co-processor load/restore ops.
			 */
			char _data[SIZE] = { 0 };

			Xstate_support xstate_support;
			Xcr0::access_t xcr0;

			struct Context : Mmio<SIZE>
			{
				struct Fpu_control         : Register<0x0,  16>  { };
				struct Simd_control_status : Register<0x18, 32> { };

				struct Xcomp : Register<0x208, 64>
				{
					struct Compact : Bitfield<63,1> {};
				};

				using Mmio<SIZE>::Mmio;
			};

			Fpu_context(Cpu &);

			void save();
			void load() const;
		} __attribute__((packed));


		struct alignas(16) Context : Cpu_state
		{
			enum Eflags {
				EFLAGS_TF     = 1 << 8,
				EFLAGS_IF_SET = 1 << 9,
				EFLAGS_IOPL_3 = 3 << 12,
			};

			Genode::Align_at<Fpu_context> fc;

			Context(bool privileged, Cpu &);

			void print(Output &output) const;

			void for_each_return_address(Const_byte_range_ptr const &stack,
			                             auto const &fn)
			{
				void **fp = (void**)rbp;
				while (stack.contains(fp) && stack.contains(fp + 1) && fp[1]) {
					fn(fp + 1);
					fp = (void **) fp[0];
				}
			}

			Fpu_context& fpu_context() { return *fc; }
		};


		struct Mmu_context
		{
			Cr3::access_t cr3;

			Mmu_context(addr_t page_table_base, addr_t id);
		};

		Cpu(Kernel::Pd &core_pd);

		/**
		 * Return kernel name of the executing CPU
		 */
		static Id executing_id();

		bool active(Mmu_context &mmu_context);
		void switch_to(Mmu_context &mmu_context);

		static void mmu_fault(Cpu_state &, Kernel::Thread_fault &fault);

		static void single_step(Context &regs, bool on);

		void invalidate_tlb(Mmu_context &mmu_context,
		                    addr_t, size_t, bool);

		static void clear_memory_region(addr_t const addr,
		                                size_t const size,
		                                bool changed_cache_properties);

		Kernel::Sys_reg_access_result user_msr_read(addr_t const, addr_t &);
		Kernel::Sys_reg_access_result user_msr_write(addr_t const, addr_t);

		bool rear(Cpu const &other) const;

		void print(Output &output) const;

		void save_before_suspend();

		auto with_vt_support(auto const &vmx_fn,
		                     auto const &svm_fn,
		                     auto const &none_fn) -> decltype(none_fn())
		{
			switch (_vt_support) {
			case Vt_support::VMX:
				return vmx_fn(*reinterpret_cast<Vmx_host_cpu_state*>(&_vt_host_buf));
			case Vt_support::SVM:
				return svm_fn(*reinterpret_cast<Svm_host_cpu_state*>(&_vt_host_buf));
			case Vt_support::NONE:
				;
			};
			return none_fn();
		}
};

#endif /* _CORE__SPEC__X86_64__CPU_H_ */
