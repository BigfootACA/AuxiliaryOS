/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef USER_BOOTMENU_PRIVATE_H
#define USER_BOOTMENU_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<ipcbus-value.h>
#include<aux/efi.h>

typedef struct lv_obj_t lv_obj_t;
struct lv_group_t;

/* bootmgrd: Entries holds what it found, as bootmenu_wire_write puts it, and Boot starts one by id. */
#define BOOTMGR_BUS_PATH "/system/bootmgr"
#define BOOTMGR_ENTRIES "Entries"

#define BOOTMENU_ID_AUXILIARYOS "auxiliaryos"
#define BOOTMENU_DEFAULT_TIMEOUT 10
#define BOOTMENU_DEVICE_MAX 32U
#define BOOTMENU_TEXT_MAX 128U
#define BOOTMENU_ID_MAX (BOOTMENU_TEXT_MAX+8U)
#define BOOTMENU_ENTRY_MAX 256U
#define BOOTMENU_VHDMAP_DIR "/run/vhdmap"
#define BOOTMENU_NAME_MAX 16U
#define BOOTMENU_ICON_MAX 128U
#define BOOTMENU_FILE_LIMIT (64U*1024U)

/* The removable-media file name UEFI looks for on this architecture. */
#if defined(__aarch64__)
#define BOOTMENU_EFI_ARCH "aa64"
#define BOOTMENU_EFI_DEFAULT "/EFI/BOOT/BOOTAA64.EFI"
#elif defined(__arm__)
#define BOOTMENU_EFI_ARCH "arm"
#define BOOTMENU_EFI_DEFAULT "/EFI/BOOT/BOOTARM.EFI"
#elif defined(__x86_64__)
#define BOOTMENU_EFI_ARCH "x64"
#define BOOTMENU_EFI_DEFAULT "/EFI/BOOT/BOOTX64.EFI"
#elif defined(__riscv)&&__riscv_xlen==64
#define BOOTMENU_EFI_ARCH "riscv64"
#define BOOTMENU_EFI_DEFAULT "/EFI/BOOT/BOOTRISCV64.EFI"
#elif defined(__riscv)&&__riscv_xlen==32
#define BOOTMENU_EFI_ARCH "riscv32"
#define BOOTMENU_EFI_DEFAULT "/EFI/BOOT/BOOTRISCV32.EFI"
#else
#error "unsupported UEFI architecture"
#endif

typedef enum bootmenu_volume_role{
	BOOTMENU_VOLUME_OTHER,
	BOOTMENU_VOLUME_ESP,
	BOOTMENU_VOLUME_XBOOTLDR,
}bootmenu_volume_role;

/* A FAT filesystem one of the backends may find boot files on. */
typedef struct bootmenu_volume{
	char device[BOOTMENU_DEVICE_MAX];
	char label[BOOTMENU_TEXT_MAX];
	/* Opened without a mount, so the EFI image gets the partition's own device path. */
	char root[BOOTMENU_DEVICE_MAX+32U];
	bootmenu_volume_role role;
	/* Where a disk image this volume is inside lives ("vda2 /vhd/pe.vhdx"), shown in place
	 * of the device: vhdmap leaves it in BOOTMENU_VHDMAP_DIR under the mapped disk's name. */
	char source[BOOTMENU_TEXT_MAX];
}bootmenu_volume;

typedef enum bootmenu_action{
	BOOTMENU_ACTION_CONTINUE,
	BOOTMENU_ACTION_EFI,
	BOOTMENU_ACTION_FOLDER,
}bootmenu_action;

typedef struct bootmenu_entry{
	char id[BOOTMENU_ID_MAX];
	char parent[BOOTMENU_ID_MAX];
	char title[BOOTMENU_TEXT_MAX];
	char detail[BOOTMENU_TEXT_MAX*2U];
	char backend[BOOTMENU_NAME_MAX];
	/* A short mark for the entry's icon; the backend name when empty. */
	char badge[BOOTMENU_NAME_MAX];
	/* The icon theme's name for what the entry starts; a generic disk when empty. */
	char icon[BOOTMENU_ICON_MAX];
	bootmenu_action action;
	/* Boot Loader Specification ordering. */
	char sort_key[64];
	char machine_id[40];
	char version[64];
	uint16_t boot_number;
	bool boot_number_valid;
	bool bad;
	char path[AUX_EFI_PATH_MAX];
	/* NUL-separated LoadOptions words for the EFI bus client. */
	char arguments[AUX_EFI_ARGUMENT_BYTES];
	size_t arguments_size;
}bootmenu_entry;

typedef struct bootmenu_list{
	bootmenu_entry*entries;
	size_t count;
	size_t capacity;
	char order[BOOTMENU_TEXT_MAX*4U];
	char hidden[BOOTMENU_TEXT_MAX*4U];
	char next_id[BOOTMENU_TEXT_MAX];
}bootmenu_list;

/* Explicit item policy and the one-shot choice used by the boot menu. */
typedef struct bootmenu_view_policy{
	const char*order;
	const char*hidden;
	const char*next_id;
	bool next_once;
	bool next_cli;
}bootmenu_view_policy;

typedef struct bootmenu_backend{
	const char*name;
	unsigned order;
	int(*scan)(const bootmenu_volume*volumes,size_t count,bootmenu_list*list);
}bootmenu_backend;

/* Keys of one Type #1 entry file; repeated keys are joined or counted. */
typedef struct bootmenu_bls_conf{
	char title[BOOTMENU_TEXT_MAX];
	char version[64];
	char machine_id[40];
	char sort_key[64];
	char architecture[16];
	char linux_path[256];
	char efi_path[256];
	char initrd[4][256];
	size_t initrd_count;
	char options[1024];
	bool devicetree;
}bootmenu_bls_conf;

typedef struct bootmenu_os_release{
	char pretty_name[BOOTMENU_TEXT_MAX];
	char name[64];
	char id[64];
	char version_id[64];
	char image_id[64];
	char image_version[64];
}bootmenu_os_release;

extern const bootmenu_backend bootmenu_backend_bls;
extern int bootmenu_backend_register(const bootmenu_backend*backend);
extern const bootmenu_backend bootmenu_backend_uefi;
extern int bootmenu_bls_entry_id(char*out,size_t size,const char*device,const char*kind,
	const char*name,size_t suffix);

extern bootmenu_entry*bootmenu_list_add(bootmenu_list*list);
extern void bootmenu_list_clear(bootmenu_list*list);
/* Resolves the requested id; NULL means discovery is still pending. */
extern const char*bootmenu_resolve_default(
	const bootmenu_list*list,const char*requested,bool settled
);
extern int bootmenu_list_set_policy(bootmenu_list*list,const bootmenu_view_policy*policy);
extern int bootmenu_entry_add_argument(bootmenu_entry*entry,const char*argument);
extern int bootmenu_entry_add_words(bootmenu_entry*entry,const char*words);
extern int bootmenu_version_compare(const char*first,const char*second);
extern void bootmenu_sort_bls(bootmenu_entry*entries,size_t count);
extern void bootmenu_view_apply(bootmenu_list*list,const bootmenu_view_policy*policy);
extern void bootmenu_view_policy_merge(bootmenu_view_policy*target,const bootmenu_view_policy*source,
	const bootmenu_view_policy*defaults);
extern bool bootmenu_view_key(uint32_t key,size_t selected,size_t count,size_t*next);
extern bool bootmenu_view_is_error_key(uint32_t key);
extern bool bootmenu_view_countdown_key(uint32_t key);
extern int bootmenu_policy_read_conf(int bus,char*order,size_t order_size,
	char*hidden,size_t hidden_size,char*next_id,size_t next_id_size);
extern size_t bootmenu_view_default_index(const bootmenu_list*list,const char*default_id,const bootmenu_view_policy*policy);
extern bool bootmenu_view_select(bool interactive,const char*selected_id,size_t selected_index,
	const char*default_id,const bootmenu_view_policy*policy,const bootmenu_list*list,
	size_t*index);
extern bool bootmenu_view_fallback(const bootmenu_list*list,size_t selected,size_t*next);
extern bool bootmenu_view_start_timeout(bool entries_loaded,bool chosen,int timeout);
extern int bootmenu_view_one_shot_payload(const bootmenu_entry*entry,void*data,size_t*length);
extern int bootmenu_view_one_shot_number(const void*data,size_t length,uint16_t*number);
extern void bootmenu_view_finish_one_shot(bootmenu_view_policy*policy,int status);
extern void bootmenu_strip_boot_counter(char*name,bool*bad);

extern int bootmenu_guid_parse(const char*text,uint8_t guid[16]);
extern int bootmenu_scan_volumes(bootmenu_volume**volumes,size_t*count);
extern int bootmenu_scan_partitions(const char*type_guid,char(**names)[BOOTMENU_DEVICE_MAX],size_t*count);
extern int bootmenu_volume_path(const bootmenu_volume*volume,const char*path,char*out,size_t size);
extern bool bootmenu_volume_has_file(const bootmenu_volume*volume,const char*path);
/* True when both files on the volume hold the same bytes. */
extern bool bootmenu_volume_same_file(const bootmenu_volume*volume,const char*first,const char*second);
extern int bootmenu_read_file(const char*path,char**data,size_t*length);
extern int bootmenu_list_directory(
	const char*path,int(*visit)(const char*name,void*opaque),void*opaque
);

extern int bootmenu_bls_parse_conf(const char*text,size_t length,bootmenu_bls_conf*conf);
extern int bootmenu_os_release_parse(const char*text,size_t length,bootmenu_os_release*release);
/* Finds a section from the PE headers at the start of a file; offset is within the file. */
extern int bootmenu_pe_section(
	const uint8_t*headers,size_t size,const char*name,size_t*offset,size_t*length
);

extern void bootmenu_wire_write(ipcbus_writer*writer,uint64_t generation,const bootmenu_list*list);
/* Appends the entries in value to list; EPROTO when value is not such a map. */
extern int bootmenu_wire_read(ipcbus_view value,uint64_t*generation,bootmenu_list*list);

extern int bootmenu_scan(bootmenu_list*list);

#endif
