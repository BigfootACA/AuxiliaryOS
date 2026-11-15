#include<defines.h>
#include<asm.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

OUTPUT_ARCH(arm)
ENTRY(kernel_entry)
SECTIONS {
	. = VIRT_KERNEL_START;
	_kernel_start = .;
	DECL_SECTION_NORMAL(.setup.head,setuphead)
	DECL_SECTION_NORMAL_ALIGN(.setup.data,setupdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.code,setupcode,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.init.data,initdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.mmu.data,mmudata,0x1000)
	DECL_SECTION_ALIGN(.text,text,0x1000,KEEP(*(.text .text.*)))
	DECL_SECTION_ALIGN(.rodata,rodata,0x1000,
		KEEP(*(.rodata .rodata.*))
		. = ALIGN(0x1000); _security_ro_start = .;
		KEEP(*(.data.security_ro))
		. = ALIGN(0x1000); _security_ro_end = .;
	)
	DECL_SECTION_ALIGN(.dyndbg,dyndbg,8,KEEP(*(.dyndbg)))
	DECL_SECTION_NORMAL_ALIGN(.dynsym,dynsym,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.dynstr,dynstr,0x1000)
	DECL_SECTION_ALIGN(.data,data,0x1000,KEEP(*(.data .data.*)))
	DECL_SECTION_ALIGN(.bss,bss,0x1000,KEEP(*(COMMON .bss .bss.*)))
	DECL_SECTION_ALIGN(.got,got,0x1000,KEEP(*(.got .got.*)))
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
DECL_SECTION_INFO(setuphead);
DECL_SECTION_INFO(setupstack);
DECL_SECTION_INFO(setupheap);
DECL_SECTION_INFO(setupdata);
DECL_SECTION_INFO(setupcode);
DECL_SECTION_INFO(mmudata);
DECL_SECTION_INFO(text);
DECL_SECTION_INFO(rodata);
DECL_SECTION_INFO(dyndbg);
DECL_SECTION_INFO(data);
DECL_SECTION_INFO(dynsym);
DECL_SECTION_INFO(dynstr);
DECL_SECTION_INFO(initdata);
DECL_SECTION_INFO(bss);
DECL_SECTION_INFO(got);
DECL_SECTION_INFO(reldyn);
DECL_SECTION_INFO(reladyn);
DECL_SECTION_INFO(symbols);
