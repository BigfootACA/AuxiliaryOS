#include<asm.h>
#include<kernel/asm.h>

OUTPUT_ARCH(arm)
ENTRY(kernel_entry)
SECTIONS {
	. = 0;
	_kernel_start = .;
	DECL_SECTION_NORMAL(.setup.head,setuphead)
	DECL_SECTION_NORMAL_ALIGN(.setup.stack,setupstack,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.heap,setupheap,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.data,setupdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.code,setupcode,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.text,text,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.rodata,rodata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.data,data,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.init.data,initdata,0x1000)
	DECL_SECTION_ALIGN(.bss,bss,0x1000,*(COMMON) *(.bss))
	DECL_SECTION_NORMAL_ALIGN(.dynsym,dynsym,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.dynstr,dynstr,0x1000)
	DECL_SECTION_NORMAL(.got,got)
	DECL_SECTION_ALIGN(.rel.dyn,reldyn,8,*(.rel .rel.*))
	DECL_SECTION_ALIGN(.rela.dyn,reladyn,8,*(.rela .rela.*))
	. = ALIGN(0x1000);
	_kernel_end = .;
	DECL_EMPTY_SECTION(.plt,"plt must empty",*(.plt) *(.plt.*) *(.iplt) *(.igot .igot.plt))
	//DECL_EMPTY_SECTION(.data.rel.ro,"relro must empty",*(.data.rel.ro))
}

DECL_SECTION_INFO(kernel);
DECL_SECTION_INFO(setuphead);
DECL_SECTION_INFO(setupstack);
DECL_SECTION_INFO(setupheap);
DECL_SECTION_INFO(setupdata);
DECL_SECTION_INFO(setupcode);
DECL_SECTION_INFO(text);
DECL_SECTION_INFO(rodata);
DECL_SECTION_INFO(data);
DECL_SECTION_INFO(dynsym);
DECL_SECTION_INFO(dynstr);
DECL_SECTION_INFO(initdata);
DECL_SECTION_INFO(bss);
DECL_SECTION_INFO(got);
DECL_SECTION_INFO(reldyn);
DECL_SECTION_INFO(reladyn);
