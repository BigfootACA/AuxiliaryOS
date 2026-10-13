#define TAG "xhci"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../xhci.h"

int xhci_scan_ports(xhci_controller*xhci){
	int first_error=0;
	if(unlikely(!xhci||!xhci->hcd.bus.registered||!xhci->running))RET(ENODEV);
	CHKRET(xhci_collect_events(xhci));
	for(unsigned port=1;port<=xhci->max_ports;port++){
		usb_device*udev=NULL;
		usb_device*existing;
		usb_speed speed;
		uint8_t*reg=xhci->op+0x400+(port-1U)*0x10;
		uint32_t value=mmio_read32(reg);
		int r;
		if(value==UINT32_MAX)return first_error?:ENODEV;
		existing=usb_find_port_device(&xhci->hcd.bus,NULL,port);
		if(existing){
			if(
				(value&(XHCI_PORT_CCS|XHCI_PORT_PED))==(XHCI_PORT_CCS|XHCI_PORT_PED)&&
				!(value&XHCI_PORT_CONNECT_CHANGE)
			){
				if(value&XHCI_PORT_CHANGE_MASK)
					mmio_write32(reg,XHCI_PORT_NEUTRAL(value)|(value&XHCI_PORT_CHANGE_MASK));
				usb_put_device(existing);
				continue;
			}
			r=usb_unregister_device(existing);
			usb_put_device(existing);
			if(r){
				if(!first_error)first_error=r;
				continue;
			}
			value=mmio_read32(reg);
			if(value==UINT32_MAX)return first_error?:ENODEV;
		}
		if(value&XHCI_PORT_CHANGE_MASK){
			uint32_t acknowledge=value&XHCI_PORT_CHANGE_MASK;
			mmio_write32(reg,XHCI_PORT_NEUTRAL(value)|acknowledge);
			value=mmio_read32(reg);
			if(value==UINT32_MAX)return first_error?:ENODEV;
		}
		if(!(value&XHCI_PORT_CCS))continue;
		r=xhci_reset_root_port(xhci,port,&speed);
		if(r==ENODEV)continue;
		if(!r)r=usb_enumerate_device(&xhci->hcd,NULL,port,speed,&udev);
		if(r)log_warn("%s port %u enumeration failed: %s",xhci->hcd.bus.name,port,strerror(r));
		if(r&&!first_error)first_error=r;
	}
	return first_error;
}
