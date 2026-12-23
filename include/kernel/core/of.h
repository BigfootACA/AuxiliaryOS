//
// Created by bigfoot on 2023/6/12.
//

#ifndef _KERNEL_OF_H
#define _KERNEL_OF_H
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of-match.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef union of_node of_node;
typedef struct of_phandle_args of_phandle_args;

#define OF_MAX_PHANDLE_ARGS 8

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

#if defined(HAVE_of_node)&&defined(HAVE_uint32_t)
struct of_phandle_args{
	of_node node;
	int args_count;
	uint32_t args[OF_MAX_PHANDLE_ARGS];
};
#define HAVE_of_phandle_args
#endif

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
/* Numeric reads update the output only when the property decodes successfully. */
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
/* Decode a reg tuple and translate it through every ancestor ranges map. */
extern int of_address_to_resource(
	of_node*node,int index,uint64_t*base,uint64_t*size
);
/* Translate an address on node's parent bus through every ancestor ranges map. */
extern int of_translate_address(of_node*node,uint64_t*address);
/* Translate a DMA address and size tuple through the consumer's DMA parent. */
extern const uint32_t*of_translate_dma_region(
	of_node*node,const uint32_t*cells,const uint32_t*end,
	uint64_t*address,uint64_t*size
);
#endif
/* Whether a property is present, as Linux of_property_read_bool(); its value is not looked at. */
extern bool of_read_bool(of_node*node,const char*name);
extern bool of_is_enabled(of_node*node);
/*
 * A driver that uses a /reserved-memory pool through memory-region says so:
 * a reusable pool nobody claims goes to the allocator after the first
 * probe round. EBUSY: the pool went to the allocator already, its RAM
 * must not be used.
 */
extern int of_reserved_memory_claim(of_node*pool);
/* Pages of RAM inside reusable pools drivers keep: counted in total memory, as used. */
extern size_t of_reserved_memory_held_pages(void);
/*
 * Give a piece of a pool's own reservation to the allocator; it stays
 * reserved when the allocator cannot take it whole, or when another
 * reservation covers part of it (EBUSY).
 */
extern int of_reserved_memory_release(uintn_t base,size_t len);
/* Give back the pools nothing uses: once, after the first probe round. */
extern void of_reserved_memory_reclaim(void);
#ifdef CONFIG_FULL_SELFTEST
/* test: make the allocator refuse every released piece */
extern void of_reserved_memory_test_fail_add(bool fail);
#endif
extern bool of_is_compatible(of_node*node,const char*compatible);
extern bool of_is_child_enabled(of_node*node,const char*child);
extern bool of_is_child_compatible(of_node*node,const char*child,const char*compatible);
#endif
#if defined(HAVE_fdt)
extern fdt*of_node_get_fdt(of_node*node);
#endif
#if defined(HAVE_of_phandle_args)
extern int of_find_node_by_phandle(of_node*from,uint32_t phandle,of_node*out);
extern int of_find_node_offset_by_phandle(fdt tree,uint32_t phandle,int*out);
extern int of_graph_get_port_by_id(of_node*parent,uint32_t id,of_node*out);
extern int of_graph_get_endpoint_by_id(
	of_node*parent,uint32_t port_id,uint32_t endpoint_id,of_node*out
);
extern int of_graph_get_remote_endpoint(of_node*endpoint,of_node*out);
extern int of_graph_get_remote_port_parent(of_node*endpoint,of_node*out);
extern int of_graph_get_next_endpoint(
	of_node*parent,const of_node*previous,of_node*out
);
extern int of_count_phandle_with_args(of_node*node,const char*list_name,const char*cells_name);
extern int of_parse_phandle_with_args(of_node*node,const char*list_name,const char*cells_name,int index,of_phandle_args*out);
extern int of_parse_phandle_with_fixed_args(of_node*node,const char*list_name,int cells_count,int index,of_phandle_args*out);
extern int of_parse_phandle_with_args_by_name(
	of_node*node,const char*list_name,const char*cells_name,const char*names_name,const char*name,of_phandle_args*out
);
#if defined(HAVE_irq_type)
extern int of_irq_get_parent(of_node*node,of_node*parent);
extern int of_irq_get(of_node*node,int index,unsigned*irq,irq_type*type);
extern int of_irq_get_affinity(of_node*node,int index,cpumask_t*mask);
extern int of_irq_get_array(of_node*node,unsigned*irqs,irq_type*types,unsigned capacity,unsigned*count);
#endif
#endif
#endif
#ifdef __cplusplus
}
#endif
#include<kernel/core/of-tree.h>
#endif
