/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"uefi_loader.h"
#include<efi/protocols/pci_io.h>
#include<efi/protocols/simple_network.h>
#include<kernel/core/boot-info.h>
#include<kernel/net/ethernet.h>

void uefi_loader_save_network(efi_system_table*st){
	efi_boot_services*bs=st->boot_services;
	efi_handle*handles=NULL;
	uintn_t count=0;
	boot_info.pci_mac_count=0;
	if(efi_error(bs->locate_handle_buffer(
		search_by_protocol,&gEfiSimpleNetworkProtocolGuid,NULL,&count,&handles
	)))return;
	if(!handles)return;
	for(uintn_t i=0;i<count;i++){
		efi_simple_network_protocol*snp=NULL;
		efi_pci_io_protocol*pci=NULL;
		efi_device_path_protocol*path=NULL;
		efi_handle parent=NULL;
		uintn_t segment,bus,device,function;
		if(efi_error(bs->handle_proto(
			handles[i],&gEfiSimpleNetworkProtocolGuid,(void**)&snp
		))||!snp||!snp->mode)continue;
		if(snp->mode->hw_addr_size!=6||snp->mode->if_type!=1||
			!ethernet_address_valid(snp->mode->cur_addr.Addr))continue;
		if(efi_error(bs->handle_proto(
			handles[i],&gEfiDevicePathProtocolGuid,(void**)&path
		))||!path)continue;
		if(efi_error(bs->locate_device_path(&gEfiPciIoProtocolGuid,&path,&parent))||!parent)continue;
		/* A remaining hardware node belongs to a child, not this PCI function. */
		if(!path||path->type==HARDWARE_DEVICE_PATH)continue;
		if(efi_error(bs->handle_proto(parent,&gEfiPciIoProtocolGuid,(void**)&pci))||
			!pci||!pci->get_location)continue;
		if(efi_error(pci->get_location(pci,&segment,&bus,&device,&function))||
			segment>UINT16_MAX||bus>UINT8_MAX||device>31||function>7)continue;
		if(boot_info.pci_mac_count==BOOT_PCI_MAC_MAX){
			/* Preserve overflow as invalid, distinct from no firmware identity. */
			boot_info.pci_mac_count=BOOT_PCI_MAC_MAX+1;
			break;
		}
		struct boot_pci_mac*entry=&boot_info.pci_macs[boot_info.pci_mac_count++];
		entry->segment=segment;
		entry->bus=bus;
		entry->devfn=(device<<3)|function;
		memcpy(entry->address,snp->mode->cur_addr.Addr,sizeof(entry->address));
	}
	bs->free_pool(handles);
}
