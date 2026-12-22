/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KIA_TEST_SHIM_H
#define KIA_TEST_SHIM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef uint32_t __be32;
typedef uint64_t __be64;
typedef unsigned int gfp_t;
typedef u64 phys_addr_t;
typedef unsigned int spinlock_t;

#define PAGE_SHIFT 12
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#define PAGE_MASK (~(PAGE_SIZE - 1UL))
#define SZ_4K 0x1000UL
#define SZ_64K 0x10000UL
#define SZ_4M 0x400000UL
#define SZ_16M 0x1000000UL
#define SZ_64M 0x4000000UL
#define SZ_4G 0x100000000ULL
#define U64_MAX (~(u64)0)
#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))
#define PAGE_ALIGN(x) ALIGN((x), PAGE_SIZE)
#define PAGE_ALIGNED(x) (((x) & (PAGE_SIZE - 1)) == 0)
#define PFN_PHYS(pfn) ((u64)(pfn) << PAGE_SHIFT)
#define PHYS_PFN(x) ((unsigned long)((u64)(x) >> PAGE_SHIFT))
#define BITS_TO_LONGS(nr) (((unsigned long)(nr) + 8 * sizeof(unsigned long) - 1) / (8 * sizeof(unsigned long)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MAX_ORDER 10
#define MAX_NUMNODES 1
#define MIGRATE_TYPES 6
#define MIGRATE_MOVABLE 1
#define GFP_KERNEL 0
#define pageblock_nr_pages 512UL
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define cpu_to_be32(x) ((__be32)(x))
#define cpu_to_be64(x) ((__be64)(x))
#define PAGE_OFFSET 0UL
#define hweight8(x) __builtin_popcount((unsigned)(x) & 0xffU)
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))

struct list_head {
	struct list_head *next, *prev;
};
#define INIT_LIST_HEAD(head) do { (head)->next = (head); (head)->prev = (head); } while (0)
#define list_empty(head) ((head)->next == (head))
#define list_for_each_entry(pos, head, member) \
	for ((pos) = container_of((head)->next, typeof(*(pos)), member); \
	     &(pos)->member != (head); \
	     (pos) = container_of((pos)->member.next, typeof(*(pos)), member))

struct page {
	unsigned long flags, private;
	struct list_head lru;
};
#define PageReserved(page) (((page)->flags & 1UL) != 0)
#define PageBuddy(page) (((page)->flags & 2UL) != 0)
#define page_private(page) ((page)->private)

struct zone { int dummy; };
struct folio { int dummy; };
struct resource { u64 start, end; };
static inline u64 resource_size(const struct resource *res) { return res->end - res->start + 1; }
struct reserved_mem { u64 base, size; };
struct property { struct property *next; };
struct device_node {
	const char *full_name;
	struct device_node *children, *sibling;
	struct property *properties;
	struct reserved_mem *rmem;
	struct resource res;
	bool has_res;
};
struct hlist_head { int dummy; };
struct hlist_bl_head { int dummy; };
struct file { int dummy; };
struct sock { int dummy; };
struct sk_buff { int dummy; };
struct genl_family { int dummy; };
struct genl_info { int dummy; };
struct netlink_notify { int dummy; };
struct notifier_block { int dummy; };
struct mutex { int dummy; };
struct dev_printk_info { int dummy; };
struct vm_struct { int dummy; };
struct vmap_area { int dummy; };

typedef unsigned long pgd_t;
typedef unsigned long p4d_t;
typedef unsigned long pud_t;
typedef unsigned long pmd_t;
typedef unsigned long pte_t;

static inline pgd_t *pgd_offset_k(unsigned long addr) { (void)addr; return NULL; }
static inline p4d_t *p4d_offset(pgd_t *pgd, unsigned long addr) { (void)pgd; (void)addr; return NULL; }
static inline pud_t *pud_offset(p4d_t *p4d, unsigned long addr) { (void)p4d; (void)addr; return NULL; }
static inline pmd_t *pmd_offset(pud_t *pud, unsigned long addr) { (void)pud; (void)addr; return NULL; }
static inline pte_t *pte_offset_kernel(pmd_t *pmd, unsigned long addr) { (void)pmd; (void)addr; return NULL; }
#define pgd_none(x) 1
#define pgd_leaf(x) 0
#define p4d_none(x) 1
#define pud_none(x) 1
#define pud_leaf(x) 0
#define pmd_none(x) 1
#define pmd_leaf(x) 0
#define pgd_addr_end(a, b) (b)
#define pud_addr_end(a, b) (b)
#define pmd_addr_end(a, b) (b)

static inline int ilog2(unsigned long v) { return v ? 63 - __builtin_clzll(v) : 0; }
static inline unsigned long crc32_le(unsigned long crc, const unsigned char *p, size_t len)
{
	(void)crc;
	(void)p;
	(void)len;
	return 0;
}
static inline int fdt_totalsize(const void *fdt) { (void)fdt; return 0; }
static inline unsigned long of_read_number(const __be32 *p, int size)
{
	(void)p;
	(void)size;
	return 0;
}
static inline bool pfn_valid(unsigned long pfn) { (void)pfn; return false; }
static inline struct page *pfn_to_page(unsigned long pfn) { (void)pfn; return NULL; }
static inline struct zone *page_zone(struct page *page) { (void)page; return NULL; }
static inline bool is_migrate_cma_page(struct page *page) { (void)page; return false; }
static inline void free_contig_range(unsigned long pfn, unsigned long nr) { (void)pfn; (void)nr; }
static inline int alloc_contig_range(unsigned long pfn, unsigned long end,
				     unsigned int migratetype, gfp_t mask)
{
	(void)pfn;
	(void)end;
	(void)migratetype;
	(void)mask;
	return 0;
}
static inline void cond_resched(void) {}
static inline bool virt_addr_valid(const void *p) { (void)p; return false; }
static inline bool is_vmalloc_addr(const void *p) { (void)p; return false; }
static inline struct page *virt_to_page(const void *p) { (void)p; return NULL; }
static inline struct page *vmalloc_to_page(const void *p) { (void)p; return NULL; }
static inline phys_addr_t page_to_phys(struct page *page) { (void)page; return 0; }
static inline const char *kbasename(const char *path)
{
	const char *p = strrchr(path, '/');

	return p ? p + 1 : path;
}

#define __pa(x) ((unsigned long)(x))
#define __pa_symbol(x) ((unsigned long)(x))
#define for_each_mem_pfn_range(i, nid, spfn, epfn, nidp) \
	for ((i) = 0; (i) < 0; (i)++)
#define for_each_child_of_node(parent, child) \
	for ((child) = (parent) ? (parent)->children : NULL; (child); (child) = (child)->sibling)
#define for_each_available_child_of_node(parent, child) for_each_child_of_node(parent, child)

static inline void of_node_put(struct device_node *np) { (void)np; }

extern struct device_node *of_find_node_by_path(const char *path);
extern struct device_node *of_find_all_nodes(struct device_node *prev);
extern const __be32 *of_get_property(struct device_node *np, const char *name, int *lenp);
extern struct reserved_mem *of_reserved_mem_lookup(struct device_node *np);
extern int of_address_to_resource(struct device_node *np, int index, struct resource *res);
extern int walk_system_ram_range(unsigned long start_pfn, unsigned long nr_pages, void *arg,
				 int (*func)(unsigned long, unsigned long, void *));
extern struct device_node *of_root;
extern const void *initial_boot_params;
extern char _text[], _end[];

#define pr_info(fmt, ...) do { } while (0)
#define pr_err(fmt, ...) do { } while (0)
#define pr_debug(fmt, ...) do { } while (0)

#endif
