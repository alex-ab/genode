/*
 * \brief   VMX virtualization
 * \author  Benjamin Lamowski
 * \author  Stefan Kalkowski
 * \date    2023-10-04
 */

/*
 * Copyright (C) 2023-2024 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <base/log.h>
#include <cpu/cpu_state.h>
#include <hw/memory_consts.h>
#include <kernel/cpu.h>
#include <platform.h>
#include <spec/x86_64/vmx.h>
#include <util/construct_at.h>
#include <util/mmio.h>

using Kernel::Cpu;
using Kernel::Vcpu;
using Board::Vmcs;
using Board::Vmcs_buf;

extern "C" addr_t _kernel_entry;

extern int __idt;


/*
 * VMX exitcodes, incomplete list.
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * Table C-1. Basic Exit Reasons
 */
enum Vmx_exitcodes : uint32_t {
	VMX_EXIT_NMI      =  0,
	VMX_EXIT_INTR     =  1,
	VMX_EXIT_INVGUEST = 33,
};


/*
 * Virtual Apic State
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * 30.1 Virtual Apic State
 */
struct Virtual_apic_state
{
	enum {
		VTPR_OFFSET = 0x80,
	};

	uint8_t pad[4096];

	uint32_t get_vtpr()
	{
		return static_cast<uint32_t>(*(pad + VTPR_OFFSET));
	}

	void set_vtpr(uint32_t vtpr)
	{
		uint32_t *tpr =
			reinterpret_cast<uint32_t *>(pad + VTPR_OFFSET);
		*tpr = vtpr;
	}
};


/*
 * Access controls
 */

/*
 * Pin-Based VM-Execution Controls
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * 25.6.1 Pin-Based VM-Execution Controls
 */

/* 25-5. Definitions of Pin-Based VM-Execution Controls */
struct Pin_based_execution_controls : Genode::Register<32>
{
	struct External_interrupt_exiting   : Bitfield<0,1> { };
	struct Bit_1                        : Bitfield<1,1> { };
	struct Bit_2                        : Bitfield<2,1> { };
	struct Nmi_exiting                  : Bitfield<3,1> { };
	struct Bit_4                        : Bitfield<4,1> { };
	struct Virtual_nmis                 : Bitfield<5,1> { };
};

/*
 * Primary VM-Exit Controls
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * Table 25-13. Definitions of Primary VM-Exit Controls
 */
struct Primary_vm_exit_controls : Genode::Register<32>
{
	struct Save_debug_controls        : Bitfield< 2,1> { };
	struct Host_address_space_size    : Bitfield< 9,1> { };
	struct Ack_interrupt_on_exit      : Bitfield<15,1> { };
	struct Save_ia32_efer             : Bitfield<20,1> { };
	struct Load_ia32_efer             : Bitfield<21,1> { };
};



/*
 * VM-Entry Controls
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * Table 25-13. Definitions of Primary VM-Exit Controls
 * 25.8.1 VM-Entry Controls
 */
struct Vm_entry_controls : Genode::Register<32>
{
	struct Load_debug_controls               : Bitfield< 2,1> { };
	struct Ia32e_mode_guest                  : Bitfield< 9,1> { };
	struct Load_ia32_efer                    : Bitfield<15,1> { };
};


/*
 * Processor-Based VM-Execution Controls
 *
 * For details, see Vol. 3C of the Intel SDM (September 2023):
 * 25.6.2 Processor-Based VM-Execution Controls
 */

/* Table 25-6. Definitions of Primary Processor-Based VM-Execution Controls */
struct Primary_proc_based_execution_controls : Genode::Register<32>
{
	struct Interrupt_window_exiting    : Bitfield< 2,1> { };
	struct Hlt_exiting                 : Bitfield< 7,1> { };
	struct Invlpg_exiting              : Bitfield< 9,1> { };
	struct Cr3_load_exiting            : Bitfield<15,1> { };
	struct Cr3_store_exiting           : Bitfield<16,1> { };
	struct Use_tpr_shadow              : Bitfield<21,1> { };
	struct Nmi_window_exiting          : Bitfield<22,1> { };
	struct Unconditional_io_exiting    : Bitfield<24,1> { };
	struct Use_io_bitmaps              : Bitfield<25,1> { };
	struct Use_msr_bitmaps             : Bitfield<28,1> { };
	struct Activate_secondary_controls : Bitfield<31,1> { };
};

/* Table 25-7. Definitions of Secondary Processor-Based VM-Execution Controls */
struct Secondary_proc_based_execution_controls : Genode::Register<32>
{
	struct Enable_ept                             : Bitfield< 1,1> { };
	struct Enable_vpid                            : Bitfield< 5,1> { };
	struct Unrestricted_guest                     : Bitfield< 7,1> { };
	struct Enable_vm_functi                       : Bitfield<13,1> { };
};


/*
 * We need to push the artifical TRAP_VMEXIT value
 * to trapno after returning from vmlauch and before
 * jumping to _kernel_entry
 */
void kernel_entry_push_trap()
{
	asm volatile(
	      "pushq %[trap_val];" /* make the stack point to trapno, the right place */
	      "jmp _kernel_entry;"
	      :
	      : [trap_val] "i"(Board::TRAP_VMEXIT)
	      : "memory");
}


Vmcs_buf::Vmcs_buf(uint32_t system_rev)
{
	bzero((void *)this, sizeof(Vmcs_buf));
	rev = system_rev;
}


Vmcs::Vmcs(Board::Vmx_host_cpu_state &host_state, Board::Vcpu_state &state)
:
	Board::Virt_interface(state), _hstate(host_state)
{
	Genode::construct_at<Vmcs_buf>((void *)(state.vmc_addr() + PAGE_SIZE),
	                               host_state.system_rev);
}


void Vmcs::initialize(addr_t page_table_phys)
{
	using Cpu = Hw::X86_64_cpu;

	Genode::construct_at<Virtual_apic_state>((void *)(vcpu_state.vmc_addr() + 2*PAGE_SIZE));

	_hstate.load(*this);

	/*
	 * Pin-Based VM-Execution Controls
	 *
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 25.6.1 Pin-Based VM-Execution Controls
	 */
	uint32_t pinbased_want = 0U;
	Pin_based_execution_controls::External_interrupt_exiting::set(pinbased_want);
	Pin_based_execution_controls::Nmi_exiting::set(pinbased_want);
	Pin_based_execution_controls::Virtual_nmis::set(pinbased_want);
	uint32_t pinbased_set = (pinbased_want | _hstate.pinbased_allowed_0)
	                        & _hstate.pinbased_allowed_1;
	_write(E_PIN_BASED_VM_EXECUTION_CTRL, pinbased_set);

	/*
	 * Primary VM-Exit Controls
	 *
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * Table 25-13. Definitions of Primary VM-Exit Controls
	 */
	uint32_t primary_exit_want = 0U;
	Primary_vm_exit_controls::Save_debug_controls::set(primary_exit_want);
	Primary_vm_exit_controls::Host_address_space_size::set(primary_exit_want);
	Primary_vm_exit_controls::Ack_interrupt_on_exit::set(primary_exit_want);
	Primary_vm_exit_controls::Save_ia32_efer::set(primary_exit_want);
	Primary_vm_exit_controls::Load_ia32_efer::set(primary_exit_want);
	uint32_t primary_exit_set =
		(primary_exit_want | _hstate.pri_exit_allowed_0) & _hstate.pri_exit_allowed_1;
	_write(E_PRIMARY_VM_EXIT_CONTROLS, primary_exit_set);

	/*
	 * VM-Entry Controls
	 *
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * Table 25-13. Definitions of Primary VM-Exit Controls
	 * 25.8.1 VM-Entry Controls
	 */
	uint32_t vm_entry_want = 0U;
	Vm_entry_controls::Load_debug_controls::set(vm_entry_want);
	Vm_entry_controls::Load_ia32_efer::set(vm_entry_want);
	uint32_t vm_entry_set =
		(vm_entry_want | _hstate.vm_entry_allowed_0) & _hstate.vm_entry_allowed_1;
	_write(E_VM_ENTRY_CONTROLS, vm_entry_set);

	_enforce_execution_controls(0U, 0U);

	size_t msr_offset = (size_t)&_msrs - (size_t)this;
	addr_t msr_store_addr = vcpu_state.vmc_phys_addr() + msr_offset;

	static constexpr size_t msr_store_count =
		sizeof(Msr_store_area) / sizeof(Msr_store_area::Msr_entry);

	_write(E_VM_EXIT_MSR_STORE_ADDRESS, msr_store_addr);
	_write(E_VM_EXIT_MSR_STORE_COUNT, msr_store_count);
	_write(E_VM_ENTRY_MSR_LOAD_ADDRESS, msr_store_addr);
	_write(E_VM_ENTRY_MSR_LOAD_COUNT, msr_store_count);

	_write(E_VM_EXIT_MSR_LOAD_ADDRESS, _hstate.host_msr_phys_addr);
	_write(E_VM_EXIT_MSR_LOAD_COUNT, msr_store_count);

	_write(E_VIRTUAL_APIC_ADDRESS, vcpu_state.vmc_phys_addr() + 2*PAGE_SIZE);

	/*
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 26.2 Other Causes Of VM Exits: Exceptions
	 */
	_write(E_EXCEPTION_BITMAP, (1 << Genode::Cpu_state::ALIGNMENT_CHECK) |
	                          (1 << Genode::Cpu_state::DEBUG));
	_write(E_PAGE_FAULT_ERROR_CODE_MASK, 0U);
	_write(E_PAGE_FAULT_ERROR_CODE_MATCH, 0U);

	/*
	 * For now, don't use CR3 targets.
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 25.6.7 CR3-Target Controls
	 */
	_write(E_CR3_TARGET_COUNT, 0U);

	/*
	 * Set the VMCS link pointer to ~0UL according to spec
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 25.4.2 Guest Non-Register State: vmcs link pointer
	 */
	_write(E_VMCS_LINK_POINTER, ~0ULL);

	/*
	 * Set up the Embedded Page Table Pointer
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 25.6.11 Extended-Page-Table Pointer (EPTP)
	 */
	struct Ept_ptr : Genode::Register<64> {
		struct Memory_type             : Bitfield< 0,3> { };
		struct Ept_walk_length_minus_1 : Bitfield< 3,3> { };
		struct Phys_addr_4k_aligned    : Bitfield<12,51> { };
	};

	enum Memory_type {
		EPT_UNCACHEABLE = 0,
		EPT_WRITEBACK   = 6,
	};

	/* We have a 4 level page table */
	const uint8_t ept_length = 4;
	Ept_ptr::access_t ept_ptr { 0 };
	Ept_ptr::Memory_type::set(ept_ptr, EPT_WRITEBACK);
	Ept_ptr::Ept_walk_length_minus_1::set(ept_ptr, ept_length - 1);
	Ept_ptr::Phys_addr_4k_aligned::set(ept_ptr, page_table_phys >> 12);
	_write(E_EPT_POINTER, ept_ptr);

	_write(E_HOST_IA32_EFER, Cpu::Ia32_efer::read());

	_write(E_HOST_CR0, Cpu::Cr0::read());
	_write(E_CR0_GUEST_HOST_MASK, _hstate.cr0_mask);
	_write(E_HOST_CR3, Cpu::Cr3::read());
	_write(E_HOST_CR4, Cpu::Cr4::read());
	_write(E_CR4_GUEST_HOST_MASK, _hstate.cr4_mask);

	/* offsets from GDT in src/core/spec/x86_64/cpu.h */
	_write(E_HOST_CS_SELECTOR, 0x8);

	_write(E_HOST_FS_SELECTOR, 0);
	_write(E_HOST_GS_SELECTOR, 0);

	_write(E_HOST_TR_BASE, _hstate.tr_base);
	/* see Cpu::Tss::init() / the tss_descriptor is in slot 5 of the GDT */
	_write(E_HOST_TR_SELECTOR, 0x28);
	_write(E_HOST_GDTR_BASE, _hstate.gdtr_base);
	_write(E_HOST_IDTR_BASE, reinterpret_cast<addr_t>(&__idt));

	_write(E_HOST_IA32_SYSENTER_ESP, _hstate.sysenter_esp);
	_write(E_HOST_IA32_SYSENTER_CS, 0x8);
	_write(E_HOST_IA32_SYSENTER_EIP, reinterpret_cast<uint64_t>(&kernel_entry_push_trap));

	/*
	 * Set the RSP to a stack offset such that kernel_entry_push_trap pushes
	 * the `TRAP_VMEXIT` value to the right place for consumption by the
	 * subsequent jump to _kernel_entry.
	 */
	_write(E_HOST_RSP, _hstate.rsp);
	_write(E_HOST_RIP, reinterpret_cast<uint64_t>(&kernel_entry_push_trap));

	_state = State::INITIALIZED;
}


/*
 * Enforce VMX intercepts
 */
void Vmcs::_enforce_execution_controls(uint32_t desired_primary,
                                       uint32_t desired_secondary)
{
	/*
	 * Processor-Based VM-Execution Controls
	 *
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 25.6.2 Processor-Based VM-Execution Controls
	 */

	/* Exit on HLT instruction */
	Primary_proc_based_execution_controls::Hlt_exiting::set(desired_primary);

	/* Enforce use of nested paging */
	Primary_proc_based_execution_controls::Invlpg_exiting::clear(desired_primary);
	Primary_proc_based_execution_controls::Cr3_load_exiting::clear(desired_primary);
	Primary_proc_based_execution_controls::Cr3_store_exiting::clear(desired_primary);
	Primary_proc_based_execution_controls::Activate_secondary_controls::set(desired_primary);
	Secondary_proc_based_execution_controls::Enable_ept::set(desired_secondary);
	Secondary_proc_based_execution_controls::Unrestricted_guest::set(desired_secondary);
	Secondary_proc_based_execution_controls::Enable_vpid::clear(desired_secondary);

	/*
	 * Always exit on IO and MSR accesses.
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 26.1.3 Instructions That Cause VM Exits Conditionally
	 */
	Primary_proc_based_execution_controls::Unconditional_io_exiting::set(desired_primary);
	Primary_proc_based_execution_controls::Use_io_bitmaps::clear(desired_primary);
	Primary_proc_based_execution_controls::Use_msr_bitmaps::clear(desired_primary);

	/*
	 * Force a Virtual task-priority register (VTPR)
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 30.1.1 Virtualized APIC Registers
	 */
	Primary_proc_based_execution_controls::Use_tpr_shadow::set(desired_primary);

	uint32_t pri_procbased_set =
		(desired_primary | _hstate.pri_procbased_allowed_0)
		& _hstate.pri_procbased_allowed_1;
	_write(E_PRI_PROC_BASED_VM_EXEC_CTRL, pri_procbased_set);

	uint32_t sec_procbased_set =
		(desired_secondary | _hstate.sec_procbased_allowed_0)
		& _hstate.sec_procbased_allowed_1;
	_write(E_SEC_PROC_BASED_VM_EXEC_CTRL, sec_procbased_set);
}


void Vmcs::store(Genode::Vcpu_state &state)
{
	using Range   = Genode::Vcpu_state::Range;
	using Segment = Genode::Vcpu_state::Segment;

	_hstate.load(*this);

	state.ip.charge(_read(E_GUEST_RIP));
	state.ip_len.charge(_read(E_VM_EXIT_INSTRUCTION_LENGTH));

	state.flags.charge(_read(E_GUEST_RFLAGS));
	state.sp.charge(_read(E_GUEST_RSP));

	state.dr7.charge(_read(E_GUEST_DR7));

	state.cr0.charge(_read(E_GUEST_CR0));
	state.cr2.charge(_cr2);
	state.cr3.charge(_read(E_GUEST_CR3));

	/* build the cr4 the guest actually observes when _reading */
	state.cr4.charge((_read(E_GUEST_CR4)       & ~_hstate.cr4_mask) |
	                 (_read(E_CR4_READ_SHADOW) &  _hstate.cr4_mask));

	state.cs.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_CS_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_CS_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_CS_LIMIT)),
				.base  = _read(E_GUEST_CS_BASE)
			});

	state.ss.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_SS_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_SS_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_SS_LIMIT)),
				.base  = _read(E_GUEST_SS_BASE)
			});

	state.es.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_ES_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_ES_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_ES_LIMIT)),
				.base  = _read(E_GUEST_ES_BASE)
			});

	state.ds.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_DS_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_DS_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_DS_LIMIT)),
				.base  = _read(E_GUEST_DS_BASE)
			});

	state.fs.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_FS_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_FS_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_FS_LIMIT)),
				.base  = _read(E_GUEST_FS_BASE)
			});

	state.gs.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_GS_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_GS_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_GS_LIMIT)),
				.base  = _read(E_GUEST_GS_BASE)
			});

	state.tr.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_TR_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_TR_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_TR_LIMIT)),
				.base  = _read(E_GUEST_TR_BASE)
			});

	state.ldtr.charge(Segment {
				.sel   = static_cast<uint16_t>(_read(E_GUEST_LDTR_SELECTOR)),
				.ar    = _ar_convert_to_genode(_read(E_GUEST_LDTR_ACCESS_RIGHTS)),
				.limit = static_cast<uint32_t>(_read(E_GUEST_LDTR_LIMIT)),
				.base  = _read(E_GUEST_LDTR_BASE)
			});

	state.gdtr.charge(Range {
				.limit = static_cast<uint32_t>(_read(E_GUEST_GDTR_LIMIT)),
				.base  = _read(E_GUEST_GDTR_BASE)
			});

	state.idtr.charge(Range {
				.limit = static_cast<uint32_t>(_read(E_GUEST_IDTR_LIMIT)),
				.base  = _read(E_GUEST_IDTR_BASE)
			});


	state.sysenter_cs.charge(_read(E_IA32_SYSENTER_CS));
	state.sysenter_sp.charge(_read(E_GUEST_IA32_SYSENTER_ESP));
	state.sysenter_ip.charge(_read(E_GUEST_IA32_SYSENTER_EIP));

	state.qual_primary.charge(_read(E_EXIT_QUALIFICATION));
	state.qual_secondary.charge(_read(E_GUEST_PHYSICAL_ADDRESS));

	/* Charging ctrl_primary and ctrl_secondary breaks Virtualbox 6 */

	if (state.exit_reason == EXIT_PAUSED || state.exit_reason == VMX_EXIT_INVGUEST) {
		state.inj_info.charge(static_cast<uint32_t>(_read(E_VM_ENTRY_INTERRUPT_INFO_FIELD)));
		state.inj_error.charge(static_cast<uint32_t>(_read(E_VM_ENTRY_EXCEPTION_ERROR_CODE)));

	} else {
		state.inj_info.charge(static_cast<uint32_t>(_read(E_IDT_VECTORING_INFORMATION_FIELD)));
		state.inj_error.charge(static_cast<uint32_t>(_read(E_IDT_VECTORING_ERROR_CODE)));
	}

	state.intr_state.charge(
	    static_cast<uint32_t>(_read(E_GUEST_INTERRUPTIBILITY_STATE)));
	state.actv_state.charge(
	    static_cast<uint32_t>(_read(E_GUEST_ACTIVITY_STATE)));

	state.tsc.charge(Hw::X86_64_cpu::rdtsc());
	state.tsc_offset.charge(_read(E_TSC_OFFSET));

	state.efer.charge(_read(E_GUEST_IA32_EFER));

	state.pdpte_0.charge(_read(E_GUEST_PDPTE0));
	state.pdpte_1.charge(_read(E_GUEST_PDPTE1));
	state.pdpte_2.charge(_read(E_GUEST_PDPTE2));
	state.pdpte_3.charge(_read(E_GUEST_PDPTE3));

	state.star.charge(_msrs.star.get());
	state.lstar.charge(_msrs.lstar.get());
	state.cstar.charge(_msrs.cstar.get());
	state.fmask.charge(_msrs.fmask.get());
	state.kernel_gs_base.charge(_msrs.kernel_gs_base.get());

	Virtual_apic_state *virtual_apic_state =
		reinterpret_cast<Virtual_apic_state *>( vcpu_state.vmc_addr() + 2*PAGE_SIZE);
	state.tpr.charge(virtual_apic_state->get_vtpr());
	state.tpr_threshold.charge(
		static_cast<uint32_t>(_read(E_TPR_THRESHOLD)));
}


void Vmcs::load(Genode::Vcpu_state &state)
{
	_hstate.load(*this);

	if (state.flags.charged()) {
		_write(E_GUEST_RFLAGS, state.flags.value());
	}

	if (state.sp.charged()) {
		_write(E_GUEST_RSP, state.sp.value());
	}

	if (state.ip.charged()) {
		_write(E_GUEST_RIP, state.ip.value());
		_write(E_VM_ENTRY_INSTRUCTION_LENGTH, state.ip_len.value());
	}

	if (state.dr7.charged()) {
		_write(E_GUEST_DR7, state.dr7.value());
	}

	if (state.cr0.charged() || state.cr2.charged() ||
	    state.cr3.charged() || state.cr4.charged()) {
		_write(E_GUEST_CR0, (state.cr0.value() & ~_hstate.cr0_mask
		                    & _hstate.cr0_fixed1) | _hstate.cr0_fixed0);
		_write(E_CR0_READ_SHADOW, (state.cr0.value() & _hstate.cr0_fixed1) | _hstate.cr0_fixed0);
		_cr2 = state.cr2.value();
		_write(E_GUEST_CR3, state.cr3.value());
		_write(E_GUEST_CR4, (state.cr4.value() & _hstate.cr4_fixed1) | _hstate.cr4_fixed0);
		_write(E_CR4_READ_SHADOW, state.cr4.value());
	}

	if (state.cs.charged() || state.ss.charged()) {
		_write(E_GUEST_CS_SELECTOR,        state.cs.value().sel);
		_write(E_GUEST_CS_ACCESS_RIGHTS,    _ar_convert_to_intel(state.cs.value().ar));
		_write(E_GUEST_CS_LIMIT,           state.cs.value().limit);
		_write(E_GUEST_CS_BASE,            state.cs.value().base);

		_write(E_GUEST_SS_SELECTOR,        state.ss.value().sel);
		_write(E_GUEST_SS_ACCESS_RIGHTS,    _ar_convert_to_intel(state.ss.value().ar));
		_write(E_GUEST_SS_LIMIT,           state.ss.value().limit);
		_write(E_GUEST_SS_BASE,            state.ss.value().base);
	}

	if (state.es.charged() ||   state.ds.charged()) {
		_write(E_GUEST_ES_SELECTOR,        state.es.value().sel);
		_write(E_GUEST_ES_ACCESS_RIGHTS,    _ar_convert_to_intel(state.es.value().ar));
		_write(E_GUEST_ES_LIMIT,           state.es.value().limit);
		_write(E_GUEST_ES_BASE,            state.es.value().base);

		_write(E_GUEST_DS_SELECTOR,        state.ds.value().sel);
		_write(E_GUEST_DS_ACCESS_RIGHTS,    _ar_convert_to_intel(state.ds.value().ar));
		_write(E_GUEST_DS_LIMIT,           state.ds.value().limit);
		_write(E_GUEST_DS_BASE,            state.ds.value().base);
	}

	if (state.fs.charged() ||   state.gs.charged()) {
		_write(E_GUEST_FS_SELECTOR,        state.fs.value().sel);
		_write(E_GUEST_FS_ACCESS_RIGHTS,    _ar_convert_to_intel(state.fs.value().ar));
		_write(E_GUEST_FS_LIMIT,           state.fs.value().limit);
		_write(E_GUEST_FS_BASE,            state.fs.value().base);

		_write(E_GUEST_GS_SELECTOR,        state.gs.value().sel);
		_write(E_GUEST_GS_ACCESS_RIGHTS,    _ar_convert_to_intel(state.gs.value().ar));
		_write(E_GUEST_GS_LIMIT,           state.gs.value().limit);
		_write(E_GUEST_GS_BASE,            state.gs.value().base);
	}

	if (state.tr.charged()) {
		_write(E_GUEST_TR_SELECTOR,        state.tr.value().sel);
		_write(E_GUEST_TR_ACCESS_RIGHTS,    _ar_convert_to_intel(state.tr.value().ar));
		_write(E_GUEST_TR_LIMIT,           state.tr.value().limit);
		_write(E_GUEST_TR_BASE,            state.tr.value().base);
	}

	if (state.ldtr.charged()) {
		_write(E_GUEST_LDTR_SELECTOR,      state.ldtr.value().sel);
		_write(E_GUEST_LDTR_ACCESS_RIGHTS,  _ar_convert_to_intel(state.ldtr.value().ar));
		_write(E_GUEST_LDTR_LIMIT,         state.ldtr.value().limit);
		_write(E_GUEST_LDTR_BASE,          state.ldtr.value().base);
	}

	if (state.gdtr.charged()) {
		_write(E_GUEST_GDTR_LIMIT,         state.gdtr.value().limit);
		_write(E_GUEST_GDTR_BASE,          state.gdtr.value().base);
	}

	if (state.idtr.charged()) {
		_write(E_GUEST_IDTR_LIMIT,         state.idtr.value().limit);
		_write(E_GUEST_IDTR_BASE,          state.idtr.value().base);
	}

	if (state.sysenter_cs.charged() || state.sysenter_sp.charged() ||
	    state.sysenter_ip.charged()) {
		_write(E_IA32_SYSENTER_CS, state.sysenter_cs.value());
		_write(E_GUEST_IA32_SYSENTER_ESP, state.sysenter_sp.value());
		_write(E_GUEST_IA32_SYSENTER_EIP, state.sysenter_ip.value());
	}

	if (state.ctrl_primary.charged() || state.ctrl_secondary.charged()) {
		_enforce_execution_controls(state.ctrl_primary.value(),
		                            state.ctrl_secondary.value());
	}

	if (state.inj_info.charged() || state.inj_error.charged()) {
		uint32_t pri_controls = static_cast<uint32_t> (_read(E_PRI_PROC_BASED_VM_EXEC_CTRL));
		uint32_t sec_controls = static_cast<uint32_t> (_read(E_SEC_PROC_BASED_VM_EXEC_CTRL));
		bool set_controls = false;

		if (state.inj_info.value() & 0x1000) {
			if (!Primary_proc_based_execution_controls::Interrupt_window_exiting::get(pri_controls)) {
				Primary_proc_based_execution_controls::Interrupt_window_exiting::set(pri_controls);
				set_controls = true;
			}
		} else {
			if (Primary_proc_based_execution_controls::Interrupt_window_exiting::get(pri_controls)) {
				Primary_proc_based_execution_controls::Interrupt_window_exiting::clear(pri_controls);
				set_controls = true;
			}
		}

		if (state.inj_info.value() & 0x2000) {
			if (!Primary_proc_based_execution_controls::Nmi_window_exiting::get(pri_controls)) {
				Primary_proc_based_execution_controls::Nmi_window_exiting::set(pri_controls);
				set_controls = true;
			}
		} else {
			if (Primary_proc_based_execution_controls::Nmi_window_exiting::get(pri_controls)) {
				Primary_proc_based_execution_controls::Nmi_window_exiting::clear(pri_controls);
				set_controls = true;
			}
		}

		if (set_controls)
			_enforce_execution_controls(pri_controls, sec_controls);

		_write(E_VM_ENTRY_INTERRUPT_INFO_FIELD,
			/* Filter out special signaling bits */
			(state.inj_info.value()     &
			(uint32_t) ~0x3000));

		_write(E_VM_ENTRY_EXCEPTION_ERROR_CODE, state.inj_error.value());
	}

	if (state.intr_state.charged()) {
		_write(E_GUEST_INTERRUPTIBILITY_STATE, state.intr_state.value());
	}

	if (state.actv_state.charged()) {
		_write(E_GUEST_ACTIVITY_STATE, state.actv_state.value());
	}

	if (state.tsc_offset.charged()) {
		/* state.tsc not used by SVM */
		_write(E_TSC_OFFSET, _read(E_TSC_OFFSET) + state.tsc_offset.value());
	}

	if (state.efer.charged()) {
		auto efer = state.efer.value();
		_write(E_GUEST_IA32_EFER, efer);

		Vm_entry_controls::access_t entry_controls =
			static_cast<Vm_entry_controls::access_t>(_read(E_VM_ENTRY_CONTROLS));
		if (Cpu::Ia32_efer::Lma::get(efer))
			Vm_entry_controls::Ia32e_mode_guest::set(entry_controls);
		else
			Vm_entry_controls::Ia32e_mode_guest::clear(entry_controls);

		_write(E_VM_ENTRY_CONTROLS, entry_controls);
	}

	if (state.pdpte_0.charged() || state.pdpte_1.charged() ||
	    state.pdpte_1.charged() || state.pdpte_2.charged()) {
		_write(E_GUEST_PDPTE0, state.pdpte_0.value());
		_write(E_GUEST_PDPTE1, state.pdpte_1.value());
		_write(E_GUEST_PDPTE2, state.pdpte_2.value());
		_write(E_GUEST_PDPTE3, state.pdpte_3.value());
	}

	if (state.star.charged() || state.lstar.charged() ||
	    state.cstar.charged() || state.fmask.charged() ||
	    state.kernel_gs_base.charged()) {
		_msrs.star.set(state.star.value());
		_msrs.lstar.set(state.lstar.value());
		_msrs.cstar.set(state.cstar.value());
		_msrs.fmask.set(state.fmask.value());
		_msrs.kernel_gs_base.set(state.kernel_gs_base.value());
	}

	Virtual_apic_state * virtual_apic_state =
		reinterpret_cast<Virtual_apic_state *>(vcpu_state.vmc_addr() + 2*PAGE_SIZE);

	if (state.tpr.charged()) {
		virtual_apic_state->set_vtpr(state.tpr.value());
		_write(E_TPR_THRESHOLD, state.tpr_threshold.value());
	}
}

__attribute__((optimize("omit-frame-pointer")))
void Vmcs::switch_world(Cpu_state &state, addr_t)
{
	_hstate.load(*this);

	Cpu::Cr2::write(_cr2);

	state.trapno = TRAP_VMEXIT;

	asm volatile(
	    "mov %[regs], %%rbx;"
	    "mov     (%%rbx), %%r8;"
	    "mov  0x8(%%rbx), %%r9;"
	    "mov 0x10(%%rbx), %%r10;"
	    "mov 0x18(%%rbx), %%r11;"
	    "mov 0x20(%%rbx), %%r12;"
	    "mov 0x28(%%rbx), %%r13;"
	    "mov 0x30(%%rbx), %%r14;"
	    "mov 0x38(%%rbx), %%r15;"
	    "mov 0x40(%%rbx), %%rax;"
	    "mov 0x50(%%rbx), %%rcx;"
	    "mov 0x58(%%rbx), %%rdx;"
	    "mov 0x60(%%rbx), %%rdi;"
	    "mov 0x68(%%rbx), %%rsi;"
	    "mov 0x70(%%rbx), %%rbp;"
	    "mov 0x48(%%rbx), %%rbx;"
	    "vmresume;"
	    "vmlaunch;"
	    :
	    : [regs] "a"(&state.r8)
	    : "memory", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
	      "rbx", "rcx", "rdi", "rsi", "rbp");
	/*
	 * Usually when exiting guest mode, VMX will jump to the address
	 * provided in E_HOST_RIP; in our case: _kernel_entry.
	 *
	 * Execution continuing after the vmlaunch instruction indicates an
	 * error in setting up VMX that should never happen. If we regularly
	 * return from this method, the vCPU thread will be removed from the
	 * scheduler.
	 *
	 * For error codes, see Intel SDM (September 2023) Vol. 3C
	 * 31.4 Vm Instruction Error Numbers
	 */
	error("VM: execution error: ", Genode::Hex(_read(Vmcs::E_VM_INSTRUCTION_ERROR)));

	asm volatile(
	      "pushq %[trap_val];"
	      "jmp _kernel_entry;"
	      :
	      : [trap_val] "i"(Board::TRAP_VMDEAD)
	      : "memory");
}


void Vmcs::release()
{
	if (_state == State::INITIALIZED) _hstate.unload(*this);
}


uint64_t Vmcs::handle_vm_exit()
{
	_cr2 = Cpu::Cr2::read();
	uint64_t exitcode = _read(E_EXIT_REASON) & 0xFFFF;

	switch (exitcode) {
		case VMX_EXIT_NMI:
			/*
			 * XXX We might need to handle host NMIs encoded in
			 * the VM_EXIT_INTERRUPT_INFORMATION field, so let's
			 * issue a warning.
			 */
			Genode::warning("VMX NMI exit occured");
			break;
		case VMX_EXIT_INTR:
			exitcode = EXIT_PAUSED;
			break;
		default:
			break;
	}

	return exitcode;
}


void Board::Vmx_host_cpu_state::unload(Vmcs &vmcs)
{
	_vmclear(vmcs.vcpu_state.vmc_phys_addr() + PAGE_SIZE);

	/*
	 * vmclear invalidates the VMCS pointer
	 * make sure to reflect this in our shadow state
	 */
	if (_current_vmcs == &vmcs)
		_current_vmcs = nullptr;
}


void Board::Vmx_host_cpu_state::load(Vmcs &vmcs)
{
	if (_current_vmcs == &vmcs)
		return;

	_current_vmcs = &vmcs;

	_vmptrld(vmcs.vcpu_state.vmc_phys_addr() + PAGE_SIZE);
}


/*
 * Setup Intel Vt-x per cpu host information.
 */
Board::Vmx_host_cpu_state::Vmx_host_cpu_state(Kernel::Pd &core_pd, Cpu &cpu)
:
	Vmcs_buf(Cpu::Ia32_vmx_basic::Rev::get(Cpu::Ia32_vmx_basic::read()))
{
	system_rev = Cpu::Ia32_vmx_basic::Rev::get(Cpu::Ia32_vmx_basic::read());

	/*
	 * Lookup physical address of this object in core's page-table,
	 * it is needed to determine Vt-x buffer addresses.
	 */
	core_pd.with_table([&] (auto &table, auto &translator) {
		table.lookup((addr_t)this, _this_phys_addr, translator).with_result(
			[&] (Genode::Ok) { },
			[&] (auto) {
				Genode::error("Cannot find host cpu object in page-table!");
		});
	});

	if (!_this_phys_addr)
		return;

	host_msr_phys_addr = _this_phys_addr + ((addr_t)&_msrs - (addr_t)this);

	/* Get pin-based controls */
	auto vmx_basic = Cpu::Ia32_vmx_basic::read();
	bool clear_controls = Cpu::Ia32_vmx_basic::Clear_controls::get(vmx_basic);

	uint64_t pinbased_ctls { };

	if (clear_controls)
		pinbased_ctls = Cpu::Ia32_vmx_true_pinbased_ctls::read();
	else
		pinbased_ctls = Cpu::Ia32_vmx_pinbased_ctls::read();

	pinbased_allowed_0 =
		Cpu::Ia32_vmx_pinbased_ctls::Allowed_0_settings::get(pinbased_ctls);

	/*
	 * Vol. 3C of the Intel SDM (September 2023):
	 * 25.6.1 Pin-Based VM-Execution Controls
	 * "Logical processors that support the 0-settings of any of these bits
	 * will support the VMX capability MSR IA32_VMX_TRUE_PIN- BASED_CTLS
	 * MSR, and software should consult this MSR to discover support for the
	 * 0-settings of these bits. Software that is not aware of the
	 * functionality of any one of these bits should set that bit to 1.
	 */
	Pin_based_execution_controls::Bit_1::set(pinbased_allowed_0);
	Pin_based_execution_controls::Bit_2::set(pinbased_allowed_0);
	Pin_based_execution_controls::Bit_4::set(pinbased_allowed_0);
	pinbased_allowed_1 =
	    Cpu::Ia32_vmx_pinbased_ctls::Allowed_1_settings::get(pinbased_ctls);

	/* Get entry controls */
	uint64_t vm_entry_ctls { };

	if (clear_controls)
		vm_entry_ctls = Cpu::Ia32_vmx_true_entry_ctls::read();
	else
		vm_entry_ctls = Cpu::Ia32_vmx_entry_ctls::read();

	vm_entry_allowed_0 =
		Cpu::Ia32_vmx_entry_ctls::Allowed_0_settings::get(vm_entry_ctls);
	vm_entry_allowed_1 =
		Cpu::Ia32_vmx_entry_ctls::Allowed_1_settings::get(vm_entry_ctls);

	/* Get primary exit controls */
	uint64_t pri_exit_ctls { };

	if (clear_controls)
		pri_exit_ctls = Cpu::Ia32_vmx_true_exit_ctls::read();
	else
		pri_exit_ctls = Cpu::Ia32_vmx_exit_ctls::read();

	pri_exit_allowed_0 =
		Cpu::Ia32_vmx_exit_ctls::Allowed_0_settings::get(pri_exit_ctls);
	pri_exit_allowed_1 =
		Cpu::Ia32_vmx_exit_ctls::Allowed_1_settings::get(pri_exit_ctls);

	/* Get primary proc-based exit controls */
	uint64_t pri_procbased_ctls { };

	if (clear_controls)
		pri_procbased_ctls = Cpu::Ia32_vmx_true_procbased_ctls::read();
	else
		pri_procbased_ctls = Cpu::Ia32_vmx_procbased_ctls::read();

	pri_procbased_allowed_0 =
		Cpu::Ia32_vmx_procbased_ctls::Allowed_0_settings::get(
			pri_procbased_ctls);
	pri_procbased_allowed_1 =
		Cpu::Ia32_vmx_procbased_ctls::Allowed_1_settings::get(
			pri_procbased_ctls);

	/*
	 * Make sure that required features are available.
	 * At this point the VM session is already established.
	 * To our knowledge the required feature set should be available on any
	 * x86_64 processor that indicated VMX support, so we resolve to panic
	 * if the required feature set is not available.
	 */
	if (!Primary_proc_based_execution_controls::
	        Activate_secondary_controls::get(pri_procbased_allowed_1)) {
		Genode::error("Processor does not support secondary controls");
		return;
	}

	/* Get secondary proc-based exec controls */
	auto sec_procbased_ctls = Cpu::Ia32_vmx_procbased_ctls2::read();
	sec_procbased_allowed_0 =
		Cpu::Ia32_vmx_procbased_ctls::Allowed_0_settings::get(
			sec_procbased_ctls);
	sec_procbased_allowed_1 =
		Cpu::Ia32_vmx_procbased_ctls::Allowed_1_settings::get(
			sec_procbased_ctls);

	if (!Secondary_proc_based_execution_controls::Enable_ept::get(
		sec_procbased_allowed_1)) {
		Genode::error("Processor does not support nested page tables");
		return;
	}

	if (!Secondary_proc_based_execution_controls::Unrestricted_guest::get(
		sec_procbased_allowed_1)) {
		Genode::error("Processor does not support Unrestricted guest mode");
		return;
	}

	if (!Primary_proc_based_execution_controls::Use_tpr_shadow::get(
		pri_procbased_allowed_1)) {
		Genode::error("Processor does not support VTPR");
		return;
	}

	/* CR0 and CR4 fixed values */
	cr0_fixed0 = Cpu::Ia32_vmx_cr0_fixed0::read();
	cr0_fixed1 = Cpu::Ia32_vmx_cr0_fixed1::read();

	/*
	 * We demand that unrestriced guest mode is used, hence don't force PE
	 * and PG
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 24.8 Restrictions on VMX Operation
	 * Yes, forced-to-one bits are in fact read from IA32_VMX_CR0_FIXED0.
	 */
	Cpu::Cr0::Pe::clear(cr0_fixed0);
	Cpu::Cr0::Pg::clear(cr0_fixed0);

	cr0_mask = ~cr0_fixed1 | cr0_fixed0;
	Cpu::Cr0::Cd::set(cr0_mask);
	Cpu::Cr0::Nw::set(cr0_mask);

	cr4_fixed0 = Cpu::Ia32_vmx_cr4_fixed0::read();
	cr4_fixed1 = Cpu::Ia32_vmx_cr4_fixed1::read();
	cr4_mask   = ~cr4_fixed1 | cr4_fixed0;

	auto feature_control = Cpu::Ia32_feature_control::read();
	if (!Cpu::Ia32_feature_control::Vmx_no_smx::get(feature_control)
	    && Cpu::Ia32_feature_control::Lock::get(feature_control)) {
			Genode::error("VMX feature disabled, but locked");
			return;
	}

	/*
	 * Store MSRs to the Host MSR Store Area so that VMX restores them on VM exit
	 *
	 * For details, see Vol. 3C of the Intel SDM (September 2023):
	 * 28.6 Loading MSRs
	 */
	_msrs.star.set(Cpu::Ia32_star::read());
	_msrs.lstar.set(Cpu::Ia32_lstar::read());
	_msrs.cstar.set(Cpu::Ia32_cstar::read());
	_msrs.fmask.set(Cpu::Ia32_fmask::read());
	_msrs.kernel_gs_base.set(Cpu::Ia32_kernel_gs_base::read());

	tr_base      = (uint64_t) &cpu.tss;
	gdtr_base    = (uint64_t) &cpu.gdt;
	sysenter_esp = (uint64_t) &cpu.tss.rsp[0];

	rsp = static_cast<Kernel::Cpu&>(cpu).stack_start()
	      - Hw::Mm::KERNEL_STACK_ERRCODE_OFFSET;

	_state = State::INITIALIZED;
}


void Board::Vmx_host_cpu_state::init_cpu()
{
	if (_state != State::INITIALIZED)
		return;

	auto cr0 = Cpu::Cr0::read();

	cr0 = (cr0 & cr0_fixed1) | cr0_fixed0;
	/* NW and CD shouln'd be set in the first place, but to be sure. */
	Cpu::Cr0::Nw::clear(cr0);
	Cpu::Cr0::Cd::clear(cr0);
	Cpu::Cr0::write(cr0);

	auto cr4 = Cpu::Cr4::read();
	cr4 = (cr4 & cr4_fixed1) | cr4_fixed0;
	Cpu::Cr4::write(cr4);

	/* Enable VMX if disabled */
	auto feature_control = Cpu::Ia32_feature_control::read();
	if (!Cpu::Ia32_feature_control::Vmx_no_smx::get(feature_control)) {
		Cpu::Ia32_feature_control::Vmx_no_smx::set(feature_control, 1);
		Cpu::Ia32_feature_control::Lock::set(feature_control, 1);
		Cpu::Ia32_feature_control::write(feature_control);
	}

	Cpu::Cr4::Vmxe::set(cr4);
	Cpu::Cr4::write(cr4);

	_vmxon(_this_phys_addr);
}
