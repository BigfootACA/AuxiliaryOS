/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-network-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/boot-info.h>
#include<kernel/net/ethernet.h>
#include<kernel/pci/pci.h>
#include<efi/efi_spec.h>
#include<efi/protocols/pci_io.h>
#include<efi/protocols/simple_network.h>
#include<errno.h>
#include<string.h>

extern void uefi_loader_save_network(efi_system_table*st);

struct network_fixture{
	efi_device_path_protocol path;
	efi_simple_network_mode mode;
	efi_simple_network_protocol snp;
	efi_pci_io_protocol pci;
	uintn_t function;
	bool no_parent;
};

static struct network_fixture ports[3];
static efi_handle handles[3];
static unsigned passed,failed,freed;

static void check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
}

static efi_status efiapi locate(
	efi_locate_search_type type,const efi_guid*guid,void*key,uintn_t*count,efi_handle**out
){
	(void)type;(void)key;
	if(memcmp(guid,&gEfiSimpleNetworkProtocolGuid,sizeof(*guid)))return EFI_NOT_FOUND;
	*count=ARRAY_SIZE(handles),*out=handles;
	return EFI_SUCCESS;
}

static efi_status efiapi protocol(efi_handle handle,const efi_guid*guid,void**out){
	for(unsigned i=0;i<ARRAY_SIZE(ports);i++){
		struct network_fixture*f=&ports[i];
		if(handle==(efi_handle)&f->snp){
			if(!memcmp(guid,&gEfiSimpleNetworkProtocolGuid,sizeof(*guid)))
				*out=&f->snp;
			else if(!memcmp(guid,&gEfiDevicePathProtocolGuid,sizeof(*guid)))
				*out=&f->path;
			else return EFI_UNSUPPORTED;
			return EFI_SUCCESS;
		}
		if(handle==(efi_handle)&f->pci&&!memcmp(guid,&gEfiPciIoProtocolGuid,sizeof(*guid))){
			*out=&f->pci;
			return EFI_SUCCESS;
		}
	}
	return EFI_NOT_FOUND;
}

static efi_status efiapi parent(
	const efi_guid*guid,efi_device_path_protocol**path,efi_handle*out
){
	if(memcmp(guid,&gEfiPciIoProtocolGuid,sizeof(*guid)))return EFI_UNSUPPORTED;
	for(unsigned i=0;i<ARRAY_SIZE(ports);i++)if(*path==&ports[i].path){
		if(ports[i].no_parent)return EFI_NOT_FOUND;
		*out=(efi_handle)&ports[i].pci;
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}

static efi_status efiapi location(
	efi_pci_io_protocol*pci,uintn_t*segment,uintn_t*bus,uintn_t*device,uintn_t*function
){
	for(unsigned i=0;i<ARRAY_SIZE(ports);i++)if(pci==&ports[i].pci){
		*segment=9,*bus=5,*device=7,*function=ports[i].function;
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}

static efi_status efiapi release(void*buffer){
	if(buffer!=handles)return EFI_INVALID_PARAMETER;
	freed++;
	return EFI_SUCCESS;
}

static int efi_network_selftest(void){
	static struct boot_info saved;
	efi_boot_services bs={
		.locate_handle_buffer=locate,
		.handle_proto=protocol,
		.locate_device_path=parent,
		.free_pool=release,
	};
	efi_system_table st={.boot_services=&bs};
	pci_domain domain={.number=9};
	pci_bus bus={.domain=&domain,.number=5};
	pci_dev pci={.bus=&bus,.devfn=(7<<3)|2};
	uint8_t address[6],expected[6]={2,3,4,5,6,7};
	saved=boot_info;
	passed=failed=freed=0;
	memzero(ports,sizeof(ports));
	for(unsigned i=0;i<ARRAY_SIZE(ports);i++){
		ports[i].function=i+2;
		ports[i].path.type=END_DEVICE_PATH_TYPE;
		ports[i].mode.hw_addr_size=6,ports[i].mode.if_type=1;
		memcpy(ports[i].mode.cur_addr.Addr,expected,sizeof(expected));
		ports[i].mode.cur_addr.Addr[5]+=i;
		ports[i].snp.mode=&ports[i].mode;
		ports[i].pci.get_location=location;
		handles[i]=(efi_handle)&ports[i].snp;
	}
	ports[2].mode.cur_addr.Addr[0]=1;
	uefi_loader_save_network(&st);
	check(boot_info.pci_mac_count==2&&freed==1,
		"SNP child resolves through its PCI parent; invalid MAC is skipped");
	memzero(ports[0].mode.cur_addr.Addr,sizeof(ports[0].mode.cur_addr.Addr));
	check(!ethernet_boot_address(&pci,address)&&!memcmp(address,expected,6),
		"copied identity survives firmware protocol memory destruction");
	pci.devfn++;
	check(!ethernet_boot_address(&pci,address)&&address[5]==8,
		"each PCI function retains its own firmware address");
	ports[1].no_parent=true;
	uefi_loader_save_network(&st);
	check(!boot_info.pci_mac_count&&freed==2,
		"unmatched PCI parent never supplies an arbitrary SNP address");
	boot_info=saved;
	log_info("EFI network self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_network,"efi-network","PCI network firmware handoff",efi_network_selftest,SELFTEST_DEFAULT);
