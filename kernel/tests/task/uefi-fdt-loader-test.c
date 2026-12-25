// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "uefi-fdt-loader-test"
#include"../../uefi/loader/uefi_loader.h"
#include<efi/efi_string.h>
#include<efi/boot_services.h>
#include<efi/guids/file_info.h>
#include<efi/protocols/loaded_image.h>
#include<libfdt.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>

#if defined(__aarch64__)
extern uint64_t fdt_phy_size;
#endif

static unsigned passed,failed;
static efi_loaded_image_protocol mock_loaded_image;
static unsigned int mock_proto_calls;
static const uint8_t mock_odd_options[4] = { 'A', 0, 0x42, 0 };
static const char16 mock_exact_options[2] = { 'A', 'B' };

typedef enum mock_file_kind{
	MOCK_FILE_NONE,
	MOCK_FILE_CMDLINE,
	MOCK_FILE_FDT_INVALID,
	MOCK_FILE_FDT_VALID,
}mock_file_kind;

static efi_simple_file_system_protocol mock_fs;
static efi_file_protocol mock_root,mock_file;
static efi_boot_services mock_boot;
static efi_system_table mock_table;
static mock_file_kind mock_file_state;
static enum { MOCK_FDT_NONE, MOCK_FDT_INVALID, MOCK_FDT_VALID } mock_fdt_mode;
static const char *mock_cmdline;
static uint8_t mock_fdt_blob[512] cdecl_attr(aligned(8));
static size_t mock_fdt_size;
static void *mock_fdt_allocation;

static bool mock_path_equals(const char16 *path,const char *want){
	while(*path=='\\'||*path=='/')path++;
	for(size_t i=0;want[i];i++)if(path[i]!=(uint8_t)want[i])return false;
	return path[strlen(want)]==0;
}

static bool mock_long_path(const char16 *path){
	size_t i=0;
	while(path[i]=='\\'||path[i]=='/')i++;
	while(path[i]=='a')i++;
	return i>=1023&&!path[i];
}

static efi_status efiapi mock_allocate_pages(
	efi_allocate_type type,efi_memory_type memory_type,uintn_t pages,efi_address *out
){
	void *memory;
	(void)type;
	(void)memory_type;
	memory=memalign(PAGE_SIZE,pages*PAGE_SIZE);
	if(!memory)return EFI_OUT_OF_RESOURCES;
	out->ptr=memory;
	if(pages>1)mock_fdt_allocation=memory;
	return EFI_SUCCESS;
}

static efi_status efiapi mock_free_pages(efi_address address,uintn_t pages){
	(void)pages;
	if(address.ptr==mock_fdt_allocation)mock_fdt_allocation=NULL;
	free(address.ptr);
	return EFI_SUCCESS;
}

static efi_status efiapi mock_locate_handles(
	efi_locate_search_type type,const efi_guid *protocol,void *key,
	uintn_t *count,efi_handle **handles
){
	(void)type;
	(void)protocol;
	(void)key;
	(void)count;
	(void)handles;
	return EFI_NOT_FOUND;
}

static efi_status efiapi mock_open_volume(
	efi_simple_file_system_protocol *fs,efi_file_protocol **out
){
	(void)fs;
	*out=&mock_root;
	return EFI_SUCCESS;
}

static efi_status efiapi mock_open(
	efi_file_protocol *root,efi_file_protocol **out,char16 *path,
	uint64_t mode,uint64_t attributes
){
	(void)root;
	(void)attributes;
	if(mode!=EFI_FILE_MODE_READ)return EFI_INVALID_PARAMETER;
	if(mock_cmdline&&mock_path_equals(path,"cmdline.txt"))
		mock_file_state=MOCK_FILE_CMDLINE;
	else if(mock_fdt_mode==MOCK_FDT_INVALID&&mock_path_equals(path,"invalid.dtb"))
		mock_file_state=MOCK_FILE_FDT_INVALID;
	else if(mock_fdt_mode==MOCK_FDT_VALID&&mock_long_path(path))
		mock_file_state=MOCK_FILE_FDT_VALID;
	else return EFI_NOT_FOUND;
	*out=&mock_file;
	return EFI_SUCCESS;
}

static efi_status efiapi mock_close(efi_file_protocol *file){
	(void)file;
	return EFI_SUCCESS;
}

static efi_status efiapi mock_get_info(
	efi_file_protocol *file,const efi_guid *guid,uintn_t *size,void *buffer
){
	efi_file_info *info=buffer;
	(void)file;
	(void)guid;
	if(*size<sizeof(*info)){
		*size=sizeof(*info);
		return EFI_BUFFER_TOO_SMALL;
	}
	memzero(info,sizeof(*info));
	switch(mock_file_state){
		case MOCK_FILE_CMDLINE:info->file_size=strlen(mock_cmdline);break;
		case MOCK_FILE_FDT_INVALID:info->file_size=4;break;
		case MOCK_FILE_FDT_VALID:info->file_size=mock_fdt_size;break;
		default:return EFI_NOT_FOUND;
	}
	return EFI_SUCCESS;
}

static efi_status efiapi mock_read(efi_file_protocol *file,uintn_t *size,void *buffer){
	size_t expected;
	(void)file;
	switch(mock_file_state){
		case MOCK_FILE_CMDLINE:expected=strlen(mock_cmdline);break;
		case MOCK_FILE_FDT_INVALID:expected=4;break;
		case MOCK_FILE_FDT_VALID:expected=mock_fdt_size;break;
		default:return EFI_NOT_FOUND;
	}
	if(*size<expected)return EFI_BUFFER_TOO_SMALL;
	if(mock_file_state==MOCK_FILE_CMDLINE)memcpy(buffer,mock_cmdline,expected);
	else if(mock_file_state==MOCK_FILE_FDT_VALID)memcpy(buffer,mock_fdt_blob,expected);
	else memzero(buffer,expected);
	*size=expected;
	return EFI_SUCCESS;
}

static efi_status efiapi mock_open_proto(
	efi_handle handle, const efi_guid * protocol, void **interface,
	efi_handle agent, efi_handle controller, uint32_t attributes
)
{
	(void)handle;
	(void)protocol;
	(void)agent;
	(void)controller;
	(void)attributes;
	*interface = &mock_loaded_image;
	return efi_success;
}

static efi_status efiapi mock_handle_proto(
	efi_handle handle, const efi_guid * protocol, void **interface
)
{
	(void)handle;
	(void)interface;
	if (!memcmp(protocol, &gEfiSimpleFileSystemProtocolGuid,
		    sizeof(*protocol))){
		mock_proto_calls++;
		*interface=&mock_fs;
		return EFI_SUCCESS;
	}
	*interface=NULL;
	return efi_not_found;
}

static efi_status efiapi mock_locate_device_path(
	const efi_guid *protocol,efi_device_path_protocol **path,efi_handle *device
){
	(void)protocol;
	(void)path;
	(void)device;
	return EFI_NOT_FOUND;
}

static bool setup_loader_fixture(void){
	mock_fs=(efi_simple_file_system_protocol){.open_volume=mock_open_volume};
	mock_root=(efi_file_protocol){.open=mock_open,.close=mock_close};
	mock_file=(efi_file_protocol){.close=mock_close,.get_info=mock_get_info,.read=mock_read};
	mock_boot=(efi_boot_services){
		.alloc_pages=mock_allocate_pages,
		.free_pages=mock_free_pages,
		.locate_handle_buffer=mock_locate_handles,
		.locate_device_path=mock_locate_device_path,
		.handle_proto=mock_handle_proto,
		.open_proto=mock_open_proto,
	};
	mock_table=(efi_system_table){.boot_services=&mock_boot};
	mock_loaded_image=(efi_loaded_image_protocol){
		.device_handle=(efi_handle)1,
		.image_base=&kernel_start,
		.image_size=(uintn_t)&kernel_end-(uintn_t)&kernel_start,
	};
	mock_file_state=MOCK_FILE_NONE;
	mock_proto_calls=0;
	return uefi_loader_parse_image((efi_handle)1,&mock_table);
}

static void release_loader_fdt(void){
	if(mock_fdt_allocation){
		(void)mock_free_pages((efi_address){.ptr=mock_fdt_allocation},0);
		fdt_phy_address=NULL;
	}
}

static void check(bool success,const char*description);

static void production_loader_tests(void){
	static char saved_cmdline[8192];
	static char long_cmdline[1030];
	cmdline_copy(saved_cmdline,sizeof(saved_cmdline));
	check(
		fdt_create_empty_tree(mock_fdt_blob,sizeof(mock_fdt_blob))==0&&
		(mock_fdt_size=fdt_totalsize(mock_fdt_blob))>0,
		"create a valid device tree fixture"
	);
	mock_cmdline="foo=last";
	cmdline_set("",0);
	check(
		setup_loader_fixture()&&
		!strcmp(cmdline_get(),"foo=last"),
		"cmdline.txt preserves a command line ending at EOF through the loader"
	);
	mock_cmdline=NULL;
	check(setup_loader_fixture(),"prepare the production UEFI FDT loader fixture");
	cmdline_set("dtb=missing.dtb",0);
	check(!uefi_loader_proc_fdt(&mock_table),"a missing explicit dtb fails closed");
	release_loader_fdt();
	mock_fdt_mode=MOCK_FDT_INVALID;
	cmdline_set("dtb=invalid.dtb",0);
	check(!uefi_loader_proc_fdt(&mock_table),"an invalid explicit dtb fails closed");
	release_loader_fdt();
	mock_fdt_mode=MOCK_FDT_VALID;
	memcpy(long_cmdline,"dtb=",4);
	memset(long_cmdline+4,'a',1024);
	long_cmdline[1028]=0;
	cmdline_set(long_cmdline,0);
	check(!uefi_loader_proc_fdt(&mock_table),"an overlong explicit dtb fails closed");
	release_loader_fdt();
	cmdline_set("",0);
	void*saved_fdt=fdt_phy_address;
#if defined(__aarch64__)
	uint64_t saved_size=fdt_phy_size;
#endif
	check(uefi_loader_proc_fdt(&mock_table)&&fdt_phy_address==mock_fdt_allocation&&
		fdt_path_offset(fdt_phy_address,"/chosen")<0,"make a device tree when firmware has none");
	check(uefi_loader_load_initrd(&mock_table,fdt_phy_address)==EFI_NOT_FOUND,"find no initrd");
	check(uefi_loader_prepare_pci(&mock_table)==EFI_SUCCESS,"prepare the PCI handoff without /chosen");
	check(uefi_loader_stop_pci(),"record the PCI handoff in the device tree");
	release_loader_fdt();
	fdt_phy_address=saved_fdt;
#if defined(__aarch64__)
	fdt_phy_size=saved_size;
#endif
	cmdline_set(saved_cmdline,strlen(saved_cmdline));
	}

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static void load_option_tests(void)
{
	static struct efi_boot_services boot;
	static struct efi_system_table table;
	static char saved_cmdline[8192];
	size_t saved_length;

	boot.open_proto = mock_open_proto;
	boot.handle_proto = mock_handle_proto;
	table.boot_services = &boot;
	cmdline_copy(saved_cmdline, sizeof(saved_cmdline));
	saved_length = strlen(saved_cmdline);
	mock_loaded_image = (efi_loaded_image_protocol) {
		.device_handle = (efi_handle)1,
		.image_base = &kernel_start,
		.image_size = (uintn_t)&kernel_end - (uintn_t)&kernel_start,
		.load_options = (void *)mock_odd_options,
		.load_options_size = 3,
	};
	mock_proto_calls = 0;
	cmdline_set("", 0);
	check(
		!uefi_loader_parse_image((efi_handle)1, &table) &&
		!mock_proto_calls && !cmdline_get_length(),
		"malformed UTF-16 LoadOptions fail closed before cmdline.txt"
	);
	mock_loaded_image.device_handle = NULL;
	mock_loaded_image.load_options = (void *)mock_exact_options;
	mock_loaded_image.load_options_size = sizeof(mock_exact_options);
	mock_proto_calls = 0;
	cmdline_set("", 0);
	check(
		uefi_loader_parse_image((efi_handle)1, &table) &&
		!mock_proto_calls && !strcmp(cmdline_get(), "AB"),
		"embedded LoadOptions at EOF convert without reading past size"
	);
	cmdline_set(saved_cmdline, saved_length);
}

static int uefi_fdt_loader_test(void){
	uint8_t blob[128]={0};
	uint8_t tree[512] cdecl_attr(aligned(8));
	efi_memory_descriptor map[]={
		{.type=efi_reserved_memory_type,.physical_start.uintn=0x1000,.pages=1},
		{.type=efi_conventional_memory,.physical_start.uintn=0x3000,.pages=1},
		{.type=efi_rs_data,.physical_start.uintn=0x5000,.pages=1},
	};
	efi_boot_mem_map memory_map={.map=map,.map_size=sizeof(map),.desc_size=sizeof(map[0])};
	const uint8_t option_bytes[4]={'A',0,0x42,0};
	char option[2]={0};
	struct fdt_header*header=(void*)blob;
	header->magic=cpu_to_fdt32(FDT_MAGIC);
	header->totalsize=cpu_to_fdt32(64);
	check(uefi_loader_fdt_file_fits(blob,sizeof(blob)),"totalsize within the file is accepted");
	check(!uefi_loader_fdt_file_fits(blob,40),"a 40-byte file cannot contain a complete header");
	header->totalsize=cpu_to_fdt32(129);
	check(!uefi_loader_fdt_file_fits(blob,sizeof(blob)),"totalsize beyond the file is rejected");
	if(fdt_create_empty_tree(tree,sizeof(tree))||
	   fdt_add_mem_rsv(tree,0x1000,0x1000)||
	   fdt_add_mem_rsv(tree,0x3000,0x1000)||
	   fdt_add_mem_rsv(tree,0x5000,0x1000)||
	   fdt_add_mem_rsv(tree,0x7000,0x1000))
		check(false,"create tree with four memory reservations");
	else{
		check(uefi_loader_clear_fdt_reservations(tree,&memory_map),
			"UEFI loader accepts a validated memory map");
		check(fdt_num_mem_rsv(tree)==2,"UEFI loader retains uncovered reservations");
		uint64_t address=0,size=0;
		check(!fdt_get_mem_rsv(tree,0,&address,&size)&&address==0x3000&&size==0x1000,
			"UEFI loader retains a conventional-memory reservation");
		check(!fdt_get_mem_rsv(tree,1,&address,&size)&&address==0x7000&&size==0x1000,
			"UEFI loader retains a reservation absent from the memory map");
	}
	if(fdt_create_empty_tree(tree,sizeof(tree))||
	   fdt_add_mem_rsv(tree,0x1000,0x2000)||
	   fdt_add_mem_rsv(tree,0x2000,0x1000))
		check(false,"create overlapping memory reservations");
	else{
		check(!uefi_loader_clear_fdt_reservations(tree,&memory_map),
			"UEFI loader rejects overlapping reservations");
		check(fdt_num_mem_rsv(tree)==2,"overlap rejection leaves reservations intact");
	}
	check(
		ustr2astrn(option,sizeof(option),(const char16*)option_bytes,3)==1&&
		option[0]=='A'&&!option[1],
		"UTF-16 conversion ignores a trailing partial code unit and retains NUL"
	);
	load_option_tests();
	production_loader_tests();
	log_info("UEFI FDT loader self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(uefi_fdt_loader, "uefi-fdt-loader",
	"UEFI loader file-size bounds", uefi_fdt_loader_test, SELFTEST_DEFAULT);
