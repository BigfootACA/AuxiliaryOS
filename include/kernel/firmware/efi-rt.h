#ifndef _KERNEL_EFI_RT_H
#define _KERNEL_EFI_RT_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct efi_runtime efi_runtime;
typedef struct efi_boot_mem_map efi_boot_mem_map;

#if \
	defined(HAVE_efi_memory_descriptor)&&\
	defined(HAVE_uintn_t)&&\
	defined(HAVE_uint32_t)
struct efi_boot_mem_map{
	efi_memory_descriptor*map;
	uintn_t map_size;
	uintn_t desc_size;
	uint32_t desc_ver;
	uintn_t map_key;
	uintn_t buff_size;
};
#define HAVE_efi_boot_mem_map
#endif
#if defined(HAVE_efi_boot_mem_map)&&defined(HAVE_bool)
extern bool efi_boot_mem_map_layout_valid(const efi_boot_mem_map*map);
extern bool efi_boot_mem_map_valid(const efi_boot_mem_map*map);
#endif
#if \
	defined(HAVE_efi_boot_mem_map)&&\
	defined(HAVE_efi_runtime_services)&&\
	defined(HAVE_efi_system_table)
struct efi_runtime{
	efi_system_table*st;
	efi_runtime_services*rt;
	efi_boot_mem_map map;
	/* The UEFI handoff map is useful even when runtime services are not. */
	bool map_expected;
	bool map_valid;
	bool map_capacity_failed;
};
#define HAVE_efi_runtime
extern efi_runtime efi_rt;
#endif
#define FOREACH_MAP(_item,_map)for(\
	(_item)=(_map)->map;\
	(void*)(_item)<(void*)(_map)->map+(_map)->map_size;\
	(_item)=(void*)(_item)+(_map)->desc_size\
)
extern void efi_runtime_prepare(void);
extern void efi_runtime_init(void);
extern void efi_runtime_fill_fdt(void);
extern void efi_runtime_clear_handoff(bool capacity_failed);
#ifdef __cplusplus
}
#endif
#endif
