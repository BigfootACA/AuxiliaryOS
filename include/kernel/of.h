//
// Created by bigfoot on 2023/6/12.
//

#ifndef _KERNEL_OF_H
#define _KERNEL_OF_H
#ifdef __cplusplus
extern "C"{
#endif

typedef union of_node of_node;
typedef struct of_match of_match;

#if defined(HAVE_fdt)&&defined(static_assert)
union of_node{
	struct{
		of_match*match;
		fdt*fdt;
		int node;
	};
	char pad[24];
};
static_assert(sizeof(of_node)==24,"of_node size mismatch");
#define HAVE_of_node
#endif

struct of_match{
	const char*compatible;
	const void*data;
};
#define HAVE_of_match

#if defined(HAVE_of_node)
#if defined(HAVE_int32_t)
extern int32_t of_get_address_cells(of_node*node);
extern int32_t of_get_size_cells(of_node*node);
#endif
extern int of_count_u8(of_node*node,const char*name);
extern int of_count_u16(of_node*node,const char*name);
extern int of_count_u32(of_node*node,const char*name);
extern int of_count_u64(of_node*node,const char*name);
extern int of_count_un(of_node*node,const char*name);
extern int of_count_string(of_node*node,const char*name);
#if defined(HAVE_size_t)
extern char*of_get_path(of_node*node,size_t*length);
extern char*of_get_name(of_node*node,size_t*length);
extern char*of_read_string(of_node*node,const char*name,size_t*length);
extern char*of_read_string_index(of_node*node,const char*name,int id,size_t*length);
#endif
#if defined(HAVE_uint8_t)
extern int of_read_u8(of_node*node,const char*name,uint8_t*val);
extern int of_read_u8_index(of_node*node,const char*name,int id,uint8_t*val);
#endif
#if defined(HAVE_uint16_t)
extern int of_read_u16(of_node*node,const char*name,uint16_t*val);
extern int of_read_u16_index(of_node*node,const char*name,int id,uint16_t*val);
#endif
#if defined(HAVE_uint32_t)
extern int of_read_u32(of_node*node,const char*name,uint32_t*val);
extern int of_read_u32_index(of_node*node,const char*name,int id,uint32_t*val);
#endif
#if defined(HAVE_uint64_t)
extern int of_read_u64(of_node*node,const char*name,uint64_t*val);
extern int of_read_u64_index(of_node*node,const char*name,int id,uint64_t*val);
#endif
#if defined(HAVE_uintn_t)
extern int of_read_un(of_node*node,const char*name,uintn_t*val);
extern int of_read_un_index(of_node*node,const char*name,int id,uintn_t*val);
#endif
#if defined(HAVE_bool)
#if defined(HAVE_uint64_t)
extern bool of_get_reg(of_node*node,int index,uint64_t*base,uint64_t*size);
extern bool of_get_ranges(of_node*node,int index,uint64_t*base,uint64_t*target,uint64_t*size);
#endif
extern bool of_is_enabled(of_node*node);
extern bool of_is_child_enabled(of_node*node,const char*child);
extern bool of_is_child_compatible(of_node*node,const char*child,const char*compatible);
#endif
#if defined(HAVE_fdt)
extern fdt*of_node_get_fdt(of_node*node);
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
