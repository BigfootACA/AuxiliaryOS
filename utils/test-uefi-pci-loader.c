/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<assert.h>
#ifndef HAVE_uintn_t
typedef uintptr_t uintn_t;
#define HAVE_uintn_t
#endif
#ifndef UINTN_MAX
#define UINTN_MAX UINTPTR_MAX
#endif
#include<efi/efi_spec.h>
#include<efi/protocols/pci_root_bridge_io.h>
#include<efi/memory-policy.h>
#include<libfdt.h>
extern void test_pci_memory_inventory(void*tree,bool stopped);

/* Compile the actual loader with host memory standing in for ECAM. */
#define _EFISTUB_H
typedef void*fdt;
static void*fdt_phy_address;
static int fdt_getprop_u32(fdt tree,int node,const char*name,int index,uint32_t*value){
	int size;
	const fdt32_t*p=fdt_getprop(tree,node,name,&size);
	if(!p||size<(index+1)*4)return -1;
	*value=fdt32_to_cpu(p[index]);return 0;
}
static bool fdt_get_reg(fdt tree,int node,int index,uint64_t*base,uint64_t*size){
	(void)index;
	int length;
	fdt64_t reg[2];
	const void*p=fdt_getprop(tree,node,"reg",&length);
	if(!p||length!=sizeof(reg))return false;
	memcpy(reg,p,sizeof(reg));
	*base=fdt64_to_cpu(reg[0]);*size=fdt64_to_cpu(reg[1]);return true;
}
void*uefi_get_cfg_table(efi_system_table*st,const efi_guid*guid){(void)st;(void)guid;return NULL;}
#ifndef PCI_LOADER_SOURCE
#define PCI_LOADER_SOURCE "../kernel/uefi/loader/pci.c"
#endif
#include PCI_LOADER_SOURCE

const efi_guid gEfiPciIoProtocolGuid={0};
static efi_pci_root_bridge_io_protocol roots[2];
static uint8_t resources[2][48];
static unsigned root_count=2,flush_count,posted,completed,delays,service_calls;
static bool flush_fail;
static efi_handle retry_controller, retry_child;
static efi_status retry_child_status;
static bool retry_pending, retry_first_failure;
static uintn_t location_segment = 2;
enum{BRIDGE,CHILD,BUS_ZERO,VGA,ENDPOINT};
static struct test_function{
	efi_pci_io_protocol io;
	uint16_t command,class;
	uint8_t prog_if;
	unsigned bus,writes,disconnects;
	bool present;
}functions[5];
static uint8_t*callback_ecam;
static const efi_guid test_root_guid={0x2f707ebb,0x4a1a,0x11d4,{0x9a,0x38,0,0x90,0x27,0x3f,0xc1,0x4d}};

static efi_status efiapi locate(efi_locate_search_type type,const efi_guid*guid,void*key,uintn_t*count,efi_handle**out){
	(void)type;(void)key;
	service_calls++;
	if(!memcmp(guid,&gEfiPciIoProtocolGuid,sizeof(*guid))){
		efi_handle found[5];
		*count=0;
		for(unsigned i=0;i<5;i++)if(functions[i].present)found[(*count)++]=(efi_handle)&functions[i];
		if(!*count)return EFI_NOT_FOUND;
		*out=malloc(*count*sizeof(**out));assert(*out);
		memcpy(*out,found,*count*sizeof(**out));
		return EFI_SUCCESS;
	}
	if(memcmp(guid,&test_root_guid,sizeof(*guid)))return EFI_NOT_FOUND;
	*out=malloc(root_count*sizeof(**out));*count=root_count;
	for(unsigned i=0;i<root_count;i++)(*out)[i]=(efi_handle)&roots[i];
	return EFI_SUCCESS;
}
static efi_status efiapi handle(efi_handle h,const efi_guid*guid,void**out){
	service_calls++;
	if(!memcmp(guid,&gEfiPciIoProtocolGuid,sizeof(*guid))&&!((struct test_function*)h)->present)return EFI_NOT_FOUND;
	*out=(void*)h;return EFI_SUCCESS;
}
static efi_status efiapi release(void*p){service_calls++;free(p);return EFI_SUCCESS;}
static efi_status efiapi open_info(efi_handle h, const efi_guid *guid,
					   efi_open_proto_info **out, uintn_t *count)
{
	service_calls++;
	*out = NULL;
	*count = 0;
	if (memcmp(guid, &gEfiPciIoProtocolGuid, sizeof(*guid)) ||
	    h != retry_controller || !retry_pending)
		return EFI_NOT_FOUND;
	*out = malloc(sizeof(**out));
	assert(*out);
	**out = (efi_open_proto_info){
		.agent = retry_controller,
		.controller = retry_child,
		.attrs = EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,
		.count = 1,
	};
	*count = 1;
	return EFI_SUCCESS;
}
static efi_status efiapi location(efi_pci_io_protocol*p,uintn_t*s,uintn_t*b,uintn_t*d,uintn_t*f){
	service_calls++;
	*s = location_segment;
	*b = ((struct test_function *)p)->bus;
	*d = 0;
	*f = 0;
	return EFI_SUCCESS;
}
static efi_status efiapi pci_read(efi_pci_io_protocol*p,efi_pci_io_protocol_width w,uint32_t off,uintn_t n,void*out){
	struct test_function*fn=(void*)p;
	service_calls++;assert(w==efi_pci_io_width_uint16&&n==1);
	assert(off == 0 || off == 0x04 || off == 0x0a);
	*(uint16_t *)out = off == 0 ? 0x1234 :
		off == 0x04 ? fn->command :
		((uint16_t)(fn->class >> 8) << 8) | (fn->class & 0xff);
	return EFI_SUCCESS;
}
static efi_status efiapi pci_write(efi_pci_io_protocol*p,efi_pci_io_protocol_width w,uint32_t off,uintn_t n,void*in){
	struct test_function*fn=(void*)p;
	service_calls++;assert(w==efi_pci_io_width_uint16&&off==PCI_COMMAND&&n==1);
	fn->command=*(uint16_t*)in;fn->writes++;return EFI_SUCCESS;
}
static efi_status efiapi disconnect(efi_handle h,efi_handle driver,efi_handle child){
	struct test_function*fn=(void*)h;
	(void)driver;(void)child;service_calls++;
	if(fn==&functions[BRIDGE])functions[CHILD].present=false;
	if (h == retry_controller && child == retry_child) {
		if (retry_child_status == EFI_SUCCESS)
			retry_pending = false;
		fn->disconnects++;
		return retry_child_status;
	}
	if (h == retry_controller && !child && retry_first_failure) {
		retry_first_failure = false;
		fn->disconnects++;
		return EFI_INVALID_PARAMETER;
	}
	if (h == retry_controller && !child && retry_child_status != EFI_SUCCESS) {
		fn->disconnects++;
		return retry_child_status;
	}
	if(fn==&functions[ENDPOINT])fn->command|=PCI_COMMAND_MASTER;
	fn->disconnects++;return EFI_SUCCESS;
}
static efi_status efiapi configuration(efi_pci_root_bridge_io_protocol*r,void**out){
	service_calls++;*out=resources[r-roots];return EFI_SUCCESS;
}
static efi_status efiapi flush(efi_pci_root_bridge_io_protocol*r){
	(void)r;service_calls++;flush_count++;
	if(flush_fail)return EFI_DEVICE_ERROR;
	completed+=posted;posted=0;return EFI_SUCCESS;
}
static efi_status efiapi stall(uintn_t us){service_calls++;delays+=us;return EFI_SUCCESS;}
static efi_status efiapi exit_callback(efi_handle image,uintn_t key){
	(void)image;(void)key;
	if (!(callback_ecam[4] & 4))
		return EFI_DEVICE_ERROR;
	callback_ecam[4]|=4;
	posted=1;callback_ecam[0x4a]=0x20;
	return EFI_SUCCESS;
}
static uint32_t property(const char*name){
	uint32_t value=UINT32_MAX;
	assert(!fdt_getprop_u32(fdt_phy_address,fdt_path_offset(fdt_phy_address,"/chosen"),name,0,&value));
	return value;
}
static void check_protocol_shutdown(efi_system_table*st){
	uint16_t classes[] = {0x0604, 0x0200, 0x0200, 0x0380, 0x0200};
	for(unsigned i=0;i<5;i++)functions[i]=(struct test_function){
		.io={.get_location=location,.pci={.read=pci_read,.write=pci_write}},
		.command = 7, .class = classes[i],
		.prog_if = i == VGA ? 0x7f : 0,
		.bus = i == BUS_ZERO ? 0 : i == CHILD ? 2 : 1,
		.present = true,
	};
	assert(!efi_error(uefi_loader_prepare_pci(st))&&!window_count);
	assert(!functions[CHILD].present);
	assert(flush_count == root_count);
	for(unsigned i=0;i<5;i++){
		assert(functions[i].command == 7 && functions[i].writes == 0);
		assert(functions[i].disconnects ==
			(i == BRIDGE || i == BUS_ZERO || i == ENDPOINT));
		functions[i].present=false;
	}
	assert(functions[VGA].prog_if == 0x7f && functions[VGA].disconnects == 0);
	assert(uefi_loader_stop_pci());
	assert(property("auxiliaryos,pci-dma-stopped")==0);
	puts("PCI loader: disconnected firmware drivers without clearing BME");
	puts("PCI loader: preserved display base class with nonzero prog-if");
}
static void check_child_disconnect_retry(efi_system_table *st)
{
	location_segment = 0;
	for (unsigned int i = 0; i < 5; i++)
		functions[i] = (struct test_function){
			.io = {.get_location = location,
				.pci = {.read = pci_read, .write = pci_write}},
			.command = 7, .class = 0x0200, .prog_if = 0,
			.bus = 0, .present = true,
	};
	retry_controller = (efi_handle)&functions[ENDPOINT];
	retry_child = (efi_handle)&functions[CHILD];
	retry_child_status = EFI_SUCCESS;
	retry_pending = true;
	retry_first_failure = true;
	assert(!efi_error(uefi_loader_prepare_pci(st)));
	assert(!retry_pending);
	assert(functions[ENDPOINT].disconnects == 3);
	assert(property("auxiliaryos,pci-dma-failures") == 0);
	assert(uefi_loader_stop_pci());
	puts("PCI loader: retried a failed child disconnect before controller teardown");

	for (unsigned int i = 0; i < 5; i++)
		functions[i] = (struct test_function){
			.io = {.get_location = location,
				.pci = {.read = pci_read, .write = pci_write}},
			.command = 7, .class = 0x0200, .prog_if = 0,
			.bus = 0, .present = true,
	};
	retry_child_status = EFI_INVALID_PARAMETER;
	retry_pending = true;
	retry_first_failure = true;
	assert(!efi_error(uefi_loader_prepare_pci(st)));
	assert(retry_pending);
	assert(uefi_loader_stop_pci());
	assert(property("auxiliaryos,pci-dma-failures") & PCI_HANDOFF_DRIVER);
	assert(property("auxiliaryos,pci-dma-stopped") == 0);
	assert(efi_memory_keep_dma(efi_loader_data, false));
	puts("PCI loader: retained the driver failure when child teardown stayed incomplete");
}
static bool stop_checked(void){
	unsigned calls=service_calls;
	bool stopped=uefi_loader_stop_pci();
	assert(service_calls==calls);
	return stopped;
}
static void check_reserved(bool stopped,uint32_t reason){
	assert(property("auxiliaryos,pci-dma-stopped")==stopped);
	assert(property("auxiliaryos,pci-dma-failures")==reason);
	assert(efi_memory_keep_dma(efi_loader_code,stopped)==!stopped);
	assert(efi_memory_keep_dma(efi_loader_data,stopped)==!stopped);
	assert(efi_memory_keep_dma(efi_bs_code,stopped)==!stopped);
	assert(efi_memory_keep_dma(efi_bs_data,stopped)==!stopped);
	assert(!efi_memory_keep_dma(efi_conventional_memory,stopped));
	test_pci_memory_inventory(fdt_phy_address,stopped);
}
static void add_root(void*tree,unsigned segment,void*ecam){
	char name[32];snprintf(name,sizeof(name),"pci%u",segment);
	int node=fdt_add_subnode(tree,0,name);
	assert(node>=0);
	fdt64_t reg[]={cpu_to_fdt64((uintptr_t)ecam),cpu_to_fdt64(1U<<20)};
	fdt32_t range[]={0,0};
	assert(!fdt_setprop(tree,node,"compatible","pci-host-ecam-generic",22));
	assert(!fdt_setprop(tree,node,"reg",reg,sizeof(reg)));
	assert(!fdt_setprop(tree,node,"bus-range",range,sizeof(range)));
	assert(!fdt_setprop_u32(tree,node,"linux,pci-domain",segment));
}

int main(int argc,char**argv){
	(void)argc;(void)argv;
	uint8_t tree[8192];
	void*ecam[2];
	for(unsigned i=0;i<2;i++){
		ecam[i]=aligned_alloc(1U<<20,1U<<20);assert(ecam[i]);memset(ecam[i],255,1U<<20);
		uint8_t*bytes=ecam[i];bytes[0]=0x34;bytes[1]=0x12;bytes[4]=7;bytes[5]=0;
		bytes[6]=0;bytes[7]=0;bytes[0x0e]=0;
		resources[i][0]=0x8a;resources[i][1]=43;resources[i][3]=2;
		resources[i][38]=1;resources[i][46]=0x79;
		roots[i]=(efi_pci_root_bridge_io_protocol){.configuration=configuration,.flush=flush,.segment=i};
	}
	efi_boot_services bs={.locate_handle_buffer=locate,.handle_proto=handle,.free_pool=release,.stall=stall,
	.disconnect_controller = disconnect, .open_proto_info = open_info};
	efi_system_table st={.boot_services=&bs};
	fdt_phy_address=tree;assert(!fdt_create_empty_tree(tree,sizeof(tree)));
	assert(fdt_add_subnode(tree,0,"chosen")>=0);
	check_protocol_shutdown(&st);
	add_root(tree,0,ecam[0]);
	/* No endpoint handles reveal the second root; it must still be rejected. */
	assert(!efi_error(uefi_loader_prepare_pci(&st)));
	assert(stop_checked());check_reserved(false,PCI_HANDOFF_COVERAGE);
	assert(property("auxiliaryos,pci-dma-failures")&PCI_HANDOFF_COVERAGE);
	add_root(tree,1,ecam[1]);
	check_child_disconnect_retry(&st);
	retry_pending = false;
	retry_first_failure = false;
	retry_child_status = EFI_SUCCESS;
	((uint8_t *)ecam[0])[4] = 7;
	posted = 3;
	assert(!efi_error(uefi_loader_prepare_pci(&st)));
	if (posted || completed != 3 || delays || ((uint8_t *)ecam[0])[4] != 7) {
		puts("FAIL: preparation host Flush or unexpected BME clear");
		return 1;
	}
	assert(stop_checked());
	check_reserved(true, 0);
	((uint8_t*)ecam[1])[4]=7;
	assert(stop_checked());check_reserved(true,0);
	assert(((uint8_t*)ecam[1])[4]==3);
	/* Enabled VC1 on a port must preserve all firmware DMA buffers. */
	uint8_t*bytes=ecam[0];
	bytes[6]=0x10;bytes[0x34]=0x40;bytes[0x40]=0x10;bytes[0x0e]=1;
	bytes[0x48]=0x10;bytes[0x49]=0;bytes[0x4a]=0;bytes[0x4b]=0;
	for(unsigned id=2;id<=9;id++){
		if(id!=2&&id!=8&&id!=9)continue;
		*(uint32_t*)(bytes+0x100)=0x10000|id;
		*(uint32_t*)(bytes+0x104)=1;
		*(uint32_t*)(bytes+0x114)=0x80000000;
		*(uint32_t*)(bytes+0x120)=0x81000000;
		assert(!efi_error(uefi_loader_prepare_pci(&st)));
		assert(stop_checked());check_reserved(false,PCI_HANDOFF_VC);
		assert(property("auxiliaryos,pci-dma-failures")&PCI_HANDOFF_VC);
	}
	*(uint32_t*)(bytes+0x120)=0;
	bytes[0x0e] = 0;
	bytes[0x4a] = 0x20;
	bytes[4] = 7;
	assert(!efi_error(uefi_loader_prepare_pci(&st)));
	assert(stop_checked());check_reserved(false,PCI_HANDOFF_PENDING);
	assert(property("auxiliaryos,pci-dma-failures")&PCI_HANDOFF_PENDING);
	bytes[0x4a] = 0;
	bytes[4] = 7;
	assert(!efi_error(uefi_loader_prepare_pci(&st)));
	callback_ecam=bytes;bs.exit_boot_services=exit_callback;
	assert(!efi_error(bs.exit_boot_services(NULL,0)));
	assert((bytes[4] & 4) && posted == 1);
	assert(stop_checked());check_reserved(false,PCI_HANDOFF_PENDING);
	assert(property("auxiliaryos,pci-dma-failures")&PCI_HANDOFF_PENDING);
	/* The delayed write still targets retained firmware-owned memory. */
	completed+=posted;posted=0;bytes[0x4a]=0;
	flush_fail=true;
	assert(!efi_error(uefi_loader_prepare_pci(&st)));
	assert(stop_checked());check_reserved(false,PCI_HANDOFF_DRIVER);
	for(unsigned i=0;i<2;i++)free(ecam[i]);
	puts("PCI loader: passed (no ECAM reservation, EBS restart, VC/MFVC/VC9 port reservation, TP timeout, Flush failure)");
	return 0;
}
