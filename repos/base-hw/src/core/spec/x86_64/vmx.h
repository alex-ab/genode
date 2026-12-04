/*
 * \brief   VMX data structure
 * \author  Benjamin Lamowski
 * \author  Stefan Kalkowski
 * \date    2023-09-26
 */

/*
 * Copyright (C) 2023-2024 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _INCLUDE__SPEC__PC__VMX_H_
#define _INCLUDE__SPEC__PC__VMX_H_

#include <base/internal/page_size.h>
#include <cpu/vcpu_state.h>

#include <hw/spec/x86_64/cpu.h>
#include <spec/x86_64/virt_interface.h>
#include <util/register.h>
#include <util/string.h>

using Genode::addr_t;
using Genode::uint8_t;
using Genode::uint16_t;
using Genode::uint32_t;
using Genode::uint64_t;

namespace Kernel { class Pd; }

namespace Board
{
	class  Cpu;
	struct Vmcs;
	struct Vmcs_buf;
	struct Msr_store_area;
	struct Vmx_host_cpu_state;
}

/*
 * MSR-store area
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * 25.7.2 VM-Exit Controls for MSRs
 */
struct alignas(16) Board::Msr_store_area
{
	struct Msr_entry
	{
		uint32_t msr_index = 0U;
		uint32_t _reserved = 0U;
		uint64_t msr_data  = 0U;

		void set(uint64_t data)
		{
			msr_data = data;
		}

		uint64_t get()
		{
			return msr_data;
		}
	} __attribute__((packed));

	Msr_entry  star          { 0xC0000081 };
	Msr_entry lstar          { 0xC0000082 };
	Msr_entry cstar          { 0xC0000083 };
	Msr_entry fmask          { 0xC0000084 };
	Msr_entry kernel_gs_base { 0xC0000102 };
};


/*
 * Physical VMCS buffer
 */
struct alignas(Genode::PAGE_SIZE) Board::Vmcs_buf
{
	union {
		uint32_t rev;
		uint8_t  pad[Genode::PAGE_SIZE];
	};

	Vmcs_buf(uint32_t rev);
};


/*
 * VMCS
 *
 * See Intel SDM (September 2023) Vol. 3C, section 24.2.
 */
class Board::Vmcs : public Board::Virt_interface
{
	private:

		Msr_store_area _msrs { };

		uint64_t _cr2 { 0 };

		Vmx_host_cpu_state &_hstate;

		enum class State {
			CREATED, INITIALIZED
		} _state { State::CREATED };

		/*
		 * VMCS field encodings
		 *
		 * See Intel SDM (September 2023) Vol. 3D, appendix B.
		 */
		enum Field_encoding : uint64_t {
			/*
			 * B.1 16-Bit Fields
			 */

			/* B.1.2 16-Bit Guest-State Fields */
			E_GUEST_ES_SELECTOR               = 0x00000800,
			E_GUEST_CS_SELECTOR               = 0x00000802,
			E_GUEST_SS_SELECTOR               = 0x00000804,
			E_GUEST_DS_SELECTOR               = 0x00000806,
			E_GUEST_FS_SELECTOR               = 0x00000808,
			E_GUEST_GS_SELECTOR               = 0x0000080A,
			E_GUEST_LDTR_SELECTOR             = 0x0000080C,
			E_GUEST_TR_SELECTOR               = 0x0000080E,

			/* B.1.3 16-Bit Host-State Fields */
			E_HOST_CS_SELECTOR                = 0x00000C02,
			E_HOST_FS_SELECTOR                = 0x00000C08,
			E_HOST_GS_SELECTOR                = 0x00000C0A,
			E_HOST_TR_SELECTOR                = 0x00000C0C,


			/*
			 * B.2 64-Bit Fields
			 */

			/* B.2.1 64-Bit Control Fields */
			E_VM_EXIT_MSR_STORE_ADDRESS       = 0x00002006,
			E_VM_EXIT_MSR_LOAD_ADDRESS        = 0x00002008,
			E_VM_ENTRY_MSR_LOAD_ADDRESS       = 0x0000200A,
			E_TSC_OFFSET                      = 0x00002010,
			E_VIRTUAL_APIC_ADDRESS            = 0x00002012,
			E_EPT_POINTER                     = 0x0000201A,

			/* B.2.2 64-Bit Read-Only Data Field */
			E_GUEST_PHYSICAL_ADDRESS          = 0x00002400,

			/* B.2.3 64-Bit Guest-State Fields */
			E_VMCS_LINK_POINTER               = 0x00002800,
			E_GUEST_IA32_EFER                 = 0x00002806,
			E_GUEST_PDPTE0                    = 0x0000280A,
			E_GUEST_PDPTE1                    = 0x0000280C,
			E_GUEST_PDPTE2                    = 0x0000280E,
			E_GUEST_PDPTE3                    = 0x00002810,

			/* B.2.4 64-Bit Host-State Fields */
			E_HOST_IA32_EFER                  = 0x00002C02,


			/*
			 * B.3 32-Bit Fields
			 */

			/* B.3.1 32-Bit Control Fields */
			E_PIN_BASED_VM_EXECUTION_CTRL     = 0x00004000,
			E_PRI_PROC_BASED_VM_EXEC_CTRL     = 0x00004002,
			E_EXCEPTION_BITMAP                = 0x00004004,
			E_PAGE_FAULT_ERROR_CODE_MASK      = 0x00004006,
			E_PAGE_FAULT_ERROR_CODE_MATCH     = 0x00004008,
			E_CR3_TARGET_COUNT                = 0x0000400A,
			E_PRIMARY_VM_EXIT_CONTROLS        = 0x0000400C,
			E_VM_EXIT_MSR_STORE_COUNT         = 0x0000400E,
			E_VM_EXIT_MSR_LOAD_COUNT          = 0x00004010,
			E_VM_ENTRY_CONTROLS               = 0x00004012,
			E_VM_ENTRY_MSR_LOAD_COUNT         = 0x00004014,
			E_VM_ENTRY_INTERRUPT_INFO_FIELD   = 0x00004016,
			E_VM_ENTRY_EXCEPTION_ERROR_CODE   = 0x00004018,
			E_VM_ENTRY_INSTRUCTION_LENGTH     = 0x0000401A,
			E_TPR_THRESHOLD                   = 0x0000401C,
			E_SEC_PROC_BASED_VM_EXEC_CTRL     = 0x0000401E,

			/* B.3.2 32-Bit Read-Only Data Fields */
			E_VM_INSTRUCTION_ERROR            = 0x00004400,
			E_EXIT_REASON                     = 0x00004402,
			E_IDT_VECTORING_INFORMATION_FIELD = 0x00004408,
			E_IDT_VECTORING_ERROR_CODE        = 0x0000440A,
			E_VM_EXIT_INSTRUCTION_LENGTH      = 0x0000440C,

			/* B.3.3 32-Bit Guest-State Fields */
			E_GUEST_ES_LIMIT                  = 0x00004800,
			E_GUEST_CS_LIMIT                  = 0x00004802,
			E_GUEST_SS_LIMIT                  = 0x00004804,
			E_GUEST_DS_LIMIT                  = 0x00004806,
			E_GUEST_FS_LIMIT                  = 0x00004808,
			E_GUEST_GS_LIMIT                  = 0x0000480A,
			E_GUEST_LDTR_LIMIT                = 0x0000480C,
			E_GUEST_TR_LIMIT                  = 0x0000480E,
			E_GUEST_GDTR_LIMIT                = 0x00004810,
			E_GUEST_IDTR_LIMIT                = 0x00004812,
			E_GUEST_ES_ACCESS_RIGHTS          = 0x00004814,
			E_GUEST_CS_ACCESS_RIGHTS          = 0x00004816,
			E_GUEST_SS_ACCESS_RIGHTS          = 0x00004818,
			E_GUEST_DS_ACCESS_RIGHTS          = 0x0000481A,
			E_GUEST_FS_ACCESS_RIGHTS          = 0x0000481C,
			E_GUEST_GS_ACCESS_RIGHTS          = 0x0000481E,
			E_GUEST_LDTR_ACCESS_RIGHTS        = 0x00004820,
			E_GUEST_TR_ACCESS_RIGHTS          = 0x00004822,
			E_GUEST_INTERRUPTIBILITY_STATE    = 0x00004824,
			E_GUEST_ACTIVITY_STATE            = 0x00004826,
			E_IA32_SYSENTER_CS                = 0x0000482A,

			/* B.3.3 32-Bit Host-State Field */
			E_HOST_IA32_SYSENTER_CS           = 0x00004C00,


			/*
			 * B.4 Natural-Width Fields
			 */

			/* B.4.1 Natural-Width Control Fields */
			E_CR0_GUEST_HOST_MASK             = 0x00006000,
			E_CR4_GUEST_HOST_MASK             = 0x00006002,
			E_CR0_READ_SHADOW                 = 0x00006004,
			E_CR4_READ_SHADOW                 = 0x00006006,

			/* B.4.2 Natural-Width Read-Only Data Fields */
			E_EXIT_QUALIFICATION              = 0x00006400,

			/* B.4.3 Natural-Width Guest-State Fields */
			E_GUEST_CR0                       = 0x00006800,
			E_GUEST_CR3                       = 0x00006802,
			E_GUEST_CR4                       = 0x00006804,
			E_GUEST_ES_BASE                   = 0x00006806,
			E_GUEST_CS_BASE                   = 0x00006808,
			E_GUEST_SS_BASE                   = 0x0000680A,
			E_GUEST_DS_BASE                   = 0x0000680C,
			E_GUEST_FS_BASE                   = 0x0000680E,
			E_GUEST_GS_BASE                   = 0x00006810,
			E_GUEST_LDTR_BASE                 = 0x00006812,
			E_GUEST_TR_BASE                   = 0x00006814,
			E_GUEST_GDTR_BASE                 = 0x00006816,
			E_GUEST_IDTR_BASE                 = 0x00006818,
			E_GUEST_DR7                       = 0x0000681A,
			E_GUEST_RSP                       = 0x0000681C,
			E_GUEST_RIP                       = 0x0000681E,
			E_GUEST_RFLAGS                    = 0x00006820,
			E_GUEST_IA32_SYSENTER_ESP         = 0x00006824,
			E_GUEST_IA32_SYSENTER_EIP         = 0x00006826,

			/* B.4.4 Natural-Width Host-State Fields */
			E_HOST_CR0                        = 0x00006C00,
			E_HOST_CR3                        = 0x00006C02,
			E_HOST_CR4                        = 0x00006C04,
			E_HOST_TR_BASE                    = 0x00006C0A,
			E_HOST_GDTR_BASE                  = 0x00006C0C,
			E_HOST_IDTR_BASE                  = 0x00006C0E,
			E_HOST_IA32_SYSENTER_ESP          = 0x00006C10,
			E_HOST_IA32_SYSENTER_EIP          = 0x00006C12,
			E_HOST_RSP                        = 0x00006C14,
			E_HOST_RIP                        = 0x00006C16,
		};

		void _enforce_execution_controls(uint32_t desired_primary,
		                                 uint32_t desired_secondary);

		static inline uint32_t _ar_convert_to_intel(uint16_t ar) {
			return ((ar << 4) & 0x1F000) | (ar & 0xFF);
		}

		static inline uint16_t _ar_convert_to_genode(uint64_t ar) {
			return ((ar >> 4) & 0x1F00) | (ar & 0xFF);
		}

		static uint64_t _read(uint32_t enc)
		{
			uint64_t val;
			asm volatile(
				"vmread %[enc], %[val];"
				: [val] "=rm"(val)
				: [enc] "rm"(static_cast<uint64_t>(enc))
				: "cc");
			return val;
		}

		static void _write(uint32_t enc, uint64_t val)
		{
			bool success = false;
			asm volatile(
				"vmwrite %[val], %[enc];"
				/* the command succeeded if CF = 0 and ZF = 0 */
				: "=@cca"(success)
				: [enc]"rm"(static_cast<uint64_t>(enc)), [val] "r"(val)
				: "cc");
			if (!success) error("VMWRITE: ", Genode::Hex(enc), " val: ",
			                    Genode::Hex(val), " failed");
		}

	public:

		Vmcs(Vmx_host_cpu_state &cpu, Board::Vcpu_state &vcpu_data);

		Virt_type virt_type() override {
			return Virt_type::VMX; }

		void initialize(addr_t page_table_phys) override;
		void load(Genode::Vcpu_state &state) override;
		void store(Genode::Vcpu_state &state) override;
		void switch_world(Genode::Cpu_state &, addr_t) override;
		uint64_t handle_vm_exit() override;
		void release() override;
};


class Board::Vmx_host_cpu_state : private Vmcs_buf
{
	private:

		Msr_store_area _msrs { };

		addr_t _this_phys_addr { 0 };

		enum class State {
			CREATED, INITIALIZED
		} _state { State::CREATED };

		Vmcs *_current_vmcs = nullptr;

		static void _vmxon(addr_t phys_addr)
		{
			bool success = false;
			asm volatile(
				"vmxon %[vmcs];"
				/* the command succeeded if CF = 0 and ZF = 0 */
				: "=@cca"(success)
				: [vmcs] "m"(phys_addr)
				: "cc");
			if (!success) error("VMXON: ", Genode::Hex(phys_addr), " failed");
		}

		static void _vmptrld(addr_t phys_addr)
		{
			bool success = false;
			asm volatile(
				"vmptrld %[vmcs];"
				/* the command succeeded if CF = 0 and ZF = 0 */
				: "=@cca"(success)
				: [vmcs] "m"(phys_addr)
				: "cc");
			if (!success) error("VMPTRLD: ", Genode::Hex(phys_addr), " failed");
		}

		static void _vmclear(addr_t phys_addr)
		{
			bool success = false;
			asm volatile(
				"vmclear %[vmcs];"
				/* the command succeeded if CF = 0 and ZF = 0 */
				: "=@cca"(success)
				: [vmcs] "m"(phys_addr)
				: "cc");
			if (!success) error("VMCLEAR: ", Genode::Hex(phys_addr), " failed");
		}

	public:

		uint32_t system_rev { 0 };
		uint32_t pinbased_allowed_0 { 0 };
		uint32_t pinbased_allowed_1 { 0 };
		uint32_t vm_entry_allowed_0 { 0 };
		uint32_t vm_entry_allowed_1 { 0 };
		uint32_t pri_exit_allowed_0 { 0 };
		uint32_t pri_exit_allowed_1 { 0 };
		uint32_t pri_procbased_allowed_0 { 0 };
		uint32_t pri_procbased_allowed_1 { 0 };
		uint32_t sec_procbased_allowed_0 { 0 };
		uint32_t sec_procbased_allowed_1 { 0 };
		uint64_t cr0_fixed0 { 0 };
		uint64_t cr0_fixed1 { 0 };
		uint64_t cr0_mask { 0 };
		uint64_t cr4_fixed0 { 0 };
		uint64_t cr4_fixed1 { 0 };
		uint64_t cr4_mask { 0 };
		uint64_t tr_base { 0 };
		uint64_t gdtr_base { 0 };
		uint64_t sysenter_esp { 0 };
		uint64_t rsp { 0 };
		uint64_t host_msr_phys_addr { 0 };

		Vmx_host_cpu_state(Kernel::Pd &core_pd, Cpu &cpu);

		void init_cpu();

		void load(Vmcs&);
		void unload(Vmcs&);
};

#endif /* _INCLUDE__SPEC__PC__VMX_H_ */
