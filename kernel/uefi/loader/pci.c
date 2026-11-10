//
// Created by bigfoot on 2023/6/14.
//

#define TAG "uefi-pci"
#include"uefi_loader.h"
#include"efi/protocols/pci_io.h"

void uefi_loader_stop_pci(efi_system_table*st){
	uint16_t ret=0;
	efi_status status;
	efi_handle*handles=NULL;
	uintn_t cnt=0,i,seg_n=0,bus_n=0,dev_n=0,fun_n=0;
	status=st->boot_services->locate_handle_buffer(
		search_by_protocol,
		&gEfiPciIoProtocolGuid,
		NULL,&cnt,&handles
	);
	if(efi_error(status)||unlikely(!handles)){
		log_warn("pci io protocol not found: %s",efi_strerr);
		return;
	}
	for(i=0;i<cnt;i++){
		efi_pci_io_protocol*proto=NULL;
		status=st->boot_services->handle_proto(
			handles[i],&gEfiPciIoProtocolGuid,
			(void**)&proto
		);
		if(unlikely(efi_error(status)||!proto))continue;
		status=proto->get_location(
			proto,&seg_n,&bus_n,&dev_n,&fun_n
		);
		if(unlikely(efi_error(status)||bus_n==0))continue;
		status=proto->pci.read(
			proto,efi_pci_io_width_fifo_uint16,
			0x0A/*PCI_CLASS_DEVICE*/,1,&ret
		);
		if(unlikely(efi_error(status)||ret==0x300/*PCI_CLASS_DISPLAY_VGA*/))continue;
		log_debug(
			"disconnect %"FMT_HN".%"FMT_HN".%"FMT_HN".%"FMT_HN,
			seg_n,bus_n,dev_n,fun_n
		);
		status=st->boot_services->disconnect_controller(handles[i],NULL,NULL);
		if(unlikely(efi_error(status)))log_warn("disconnect failed: %s",efi_strerr);
	}
	for(i=0;i<cnt;i++){
		efi_pci_io_protocol*proto=NULL;
		status=st->boot_services->handle_proto(
			handles[i],&gEfiPciIoProtocolGuid,
			(void**)&proto
		);
		if(unlikely(efi_error(status)||!proto))continue;
		status=proto->get_location(
			proto,&seg_n,&bus_n,&dev_n,&fun_n
		);
		if(unlikely(efi_error(status)))continue;
		status=proto->pci.read(
			proto,efi_pci_io_width_fifo_uint16,
			0x0A/*PCI_CLASS_DEVICE*/,1,&ret
		);
		/* Firmware can still flush endpoint I/O during ExitBootServices. */
		if(unlikely(efi_error(status)||ret!=0x604/*PCI_CLASS_BRIDGE_PCI*/))continue;
		status=proto->pci.read(
			proto,efi_pci_io_width_fifo_uint16,
			0x04/*PCI_COMMAND*/,1,&ret
		);
		if(unlikely(efi_error(status)||!(ret&0x04/*PCI_COMMAND_MASTER*/)))continue;
		log_debug(
			"disable busmastering %"FMT_HN".%"FMT_HN".%"FMT_HN".%"FMT_HN,
			seg_n,bus_n,dev_n,fun_n
		);
		ret&=~0x04/*PCI_COMMAND*/;
		status=proto->pci.write(
			proto,efi_pci_io_width_fifo_uint16,
			0x04/*PCI_COMMAND*/,1,&ret
		);
		if(unlikely(efi_error(status)))log_warn("disable failed: %s",efi_strerr);
	}
}
