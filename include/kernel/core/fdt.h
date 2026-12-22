//
// Created by bigfoot on 2023/6/4.
//

#ifndef _KERNEL_FDT_H
#define _KERNEL_FDT_H
#ifdef __cplusplus
extern "C"{
#endif
typedef void*fdt;
#define HAVE_fdt
#if defined(HAVE_int32_t)
extern int32_t fdt_get_address_cells(fdt fdt,int off);
extern int32_t fdt_get_size_cells(fdt fdt,int off);
#endif
#if defined(HAVE_uint8_t)
extern int fdt_getprop_u8(fdt fdt,int off,const char*name,int id,uint8_t*val);
#endif
#if defined(HAVE_uint16_t)
extern int fdt_getprop_u16(fdt fdt,int off,const char*name,int id,uint16_t*val);
#endif
#if defined(HAVE_uint32_t)
extern int fdt_getprop_u32(fdt fdt,int off,const char*name,int id,uint32_t*val);
#endif
#if defined(HAVE_uint64_t)
extern int fdt_getprop_u64(fdt fdt,int off,const char*name,int id,uint64_t*val);
#endif
#if defined(HAVE_uintn_t)
extern int fdt_getprop_un(fdt fdt,int off,const char*name,int id,uintn_t*val);
#endif
#if defined(HAVE_bool)
#if defined(HAVE_uint64_t)
extern bool fdt_get_reg(fdt fdt,int off,int index,uint64_t*base,uint64_t*size);
extern bool fdt_get_reg_with_parent(fdt fdt,int off,int parent,int index,uint64_t*base,uint64_t*size);
/* Zero for a tuple (size may be zero), -FDT_ERR_NOTFOUND for no physical memory, otherwise an error. */
extern int fdt_get_reserved_reg(fdt fdt,int off,int index,uint64_t*base,uint64_t*size);
extern bool fdt_reserved_range_nomap(fdt fdt,int off,uint64_t base,uint64_t size);
extern int fdt_get_reserved_reg_with_parent(fdt fdt,int parent,int off,int index,uint64_t*base,uint64_t*size);
extern bool fdt_range_memory(fdt fdt,uint64_t base,uint64_t size);
extern bool fdt_get_reserved_alloc(fdt fdt,int off,int index,uint64_t*base,uint64_t*length,uint64_t*size,uint64_t*alignment);
extern bool fdt_get_reserved_alloc_with_parent(fdt fdt,int parent,int off,int index,uint64_t*base,uint64_t*length,uint64_t*size,uint64_t*alignment);
extern bool fdt_set_reserved_alloc(fdt fdt,int off,uint64_t base,uint64_t size);
extern void fdt_clear_reserved_allocs(fdt fdt);
extern bool fdt_get_ranges(fdt fdt,int off,int index,uint64_t*base,uint64_t*target,uint64_t*size);
extern bool fdt_get_memory(fdt fdt,int index,uint64_t*base,uint64_t*size);
#endif
#if defined(HAVE_size_t)
extern bool fdt_get_initrd(fdt fdt,void**initrd,size_t*size);
#endif
extern bool fdt_is_enabled(fdt fdt,int off);
#endif
#ifdef __cplusplus
}
#endif
#endif
