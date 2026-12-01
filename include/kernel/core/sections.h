#ifndef _KERNEL_SECTIONS_H
#define _KERNEL_SECTIONS_H
#ifdef __cplusplus
extern "C"{
#endif
extern void*fdt_phy_address;
extern void*fdt_virt_address;
extern void*image_phy_start;
extern void*image_virt_start;
#define image_start image_virt_start
#define fdt_address fdt_virt_address
#if defined(HAVE_size_t)&&defined(HAVE_uint8_t)&&defined(cdecl_attr_unused)
#define DECL_SECTION_INFO_VAR(name)\
	extern uint8_t name##_end[];\
	extern uint8_t name##_start[];
#endif
#if defined(DECL_SECTION_INFO_VAR)
DECL_SECTION_INFO_VAR(setuphead);
DECL_SECTION_INFO_VAR(setupdata);
DECL_SECTION_INFO_VAR(setupheap);
DECL_SECTION_INFO_VAR(setupstack);
DECL_SECTION_INFO_VAR(setupcode);
DECL_SECTION_INFO_VAR(text);
DECL_SECTION_INFO_VAR(rodata);
DECL_SECTION_INFO_VAR(data);
DECL_SECTION_INFO_VAR(symbols);
DECL_SECTION_INFO_VAR(initdata);
DECL_SECTION_INFO_VAR(dyndbg);
DECL_SECTION_INFO_VAR(mmudata);
DECL_SECTION_INFO_VAR(bss);
DECL_SECTION_INFO_VAR(got);
DECL_SECTION_INFO_VAR(kernel);
#endif
#ifdef __cplusplus
}
#endif
#endif
