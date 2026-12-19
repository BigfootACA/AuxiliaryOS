#include<asm.h>
#include<defines.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include"../../cpu/hyp-fixup.h"

OUTPUT_ARCH(aarch64)
ENTRY(kernel_entry)
SECTIONS {
	. = VIRT_KERNEL_START;
	_kernel_start = .;
	DECL_SECTION_NORMAL(.setup.head,setuphead)
	DECL_SECTION_NORMAL_ALIGN(.setup.data,setupdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.code,setupcode,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.init.data,initdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.mmu.data,mmudata,0x1000)
	DECL_SECTION_ALIGN(
		.text,text,0x1000,
		KEEP(*(.text .text.*))
		. = ALIGN(0x1000);
		_hyp_text_start = .;
		KEEP(*(.hyp.text .hyp.text.*))
		. = ALIGN(0x1000);
		_hyp_text_end = .;
	)
	DECL_SECTION_ALIGN(
		.rodata,rodata,0x1000,
		_hyp_rodata_start = .;
		__hyp_ex_table_start = .;
		KEEP(*(.hyp.ex_table))
		__hyp_ex_table_end = .;
		ASSERT(((__hyp_ex_table_end-__hyp_ex_table_start)%HYP_FIXUP_ENTRY_SIZE)==0,"invalid EL2 exception table");
		. = ALIGN(0x1000);
		_hyp_rodata_end = .;
		KEEP(*(.rodata .rodata.*))
		. = ALIGN(0x1000);
		_security_ro_start = .;
		KEEP(*(.data.security_ro))
		. = ALIGN(0x1000);
		_security_ro_end = .;
	)
	DECL_SECTION_ALIGN(.dyndbg,dyndbg,8,KEEP(*(.dyndbg)))
	DECL_SECTION_ALIGN(.data,data,0x1000,KEEP(*(.data .data.*)))
	DECL_SECTION_ALIGN(
		.bss,bss,0x1000,
		KEEP(*(COMMON .bss))
		. = ALIGN(0x1000);
		_hyp_data_start = .;
		KEEP(*(.hyp.bss .hyp.bss.*))
		. = ALIGN(0x1000);
		_hyp_data_end = .;
	)
	DECL_SECTION_NORMAL(.got,got)
	DECL_SECTION_ALIGN(.rel.dyn,reldyn,8,*(.rel .rel.*))
	DECL_SECTION_ALIGN(.rela.dyn,reladyn,8,*(.rela .rela.*))
	DECL_SECTION_NORMAL_ALIGN(.setup.stack,setupstack,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.heap,setupheap,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.symbols,symbols,0x1000)
	. = ALIGN(0x1000);
	_kernel_end = .;
	/DISCARD/ : {
		*(.info .info.*)
	}
	DECL_EMPTY_SECTION(.plt,"plt must empty",*(.plt) *(.plt.*) *(.iplt) *(.igot .igot.plt))
}

DECL_SECTION_INFO(kernel);
#if CONFIG_KERNEL_IMAGE_SIZE_MAX > 0
ASSERT(_kernel_size <= (CONFIG_KERNEL_IMAGE_SIZE_MAX * 0x100000),
	"arm64 boot image exceeds CONFIG_KERNEL_IMAGE_SIZE_MAX (MiB)");
#endif
DECL_SECTION_INFO(setuphead);
DECL_SECTION_INFO(setupstack);
DECL_SECTION_INFO(setupheap);
DECL_SECTION_INFO(setupdata);
DECL_SECTION_INFO(setupcode);
ASSERT(arm64_register_policy >= setupcode_start && arm64_register_policy < setupcode_end,
	"arm64 register policy must remain in early setup code");
DECL_SECTION_INFO(mmudata);
DECL_SECTION_INFO(text);
DECL_SECTION_INFO(rodata);
DECL_SECTION_INFO(dyndbg);
DECL_SECTION_INFO(data);
DECL_SECTION_INFO(symbols);
DECL_SECTION_INFO(initdata);
DECL_SECTION_INFO(bss);
DECL_SECTION_INFO(got);
DECL_SECTION_INFO(reldyn);
DECL_SECTION_INFO(reladyn);
