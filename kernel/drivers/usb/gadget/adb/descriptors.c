/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/usb/usb-composite.h>
#include"adb.h"

typedef struct adb_descriptors{
	usb_interface_descriptor interface;
	usb_endpoint_descriptor bulk_out;
	usb_endpoint_descriptor bulk_in;
}cdecl_attr_packed adb_descriptors;

static_assert(sizeof(adb_descriptors)==23,"ADB descriptor size mismatch");

int adb_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
){
	adb_descriptors descriptor;
	uint16_t packet;
	if(unlikely(!function||!buffer||!length))return EINVAL;
	if(capacity<sizeof(descriptor))return ENOSPC;
	if(other_speed)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	memzero(&descriptor,sizeof(descriptor));
	descriptor.interface.bLength=sizeof(descriptor.interface);
	descriptor.interface.bDescriptorType=USB_DT_INTERFACE;
	descriptor.interface.bInterfaceNumber=usb_function_interface(function,0);
	descriptor.interface.bNumEndpoints=2;
	descriptor.interface.bInterfaceClass=USB_CLASS_VENDOR_SPEC;
	descriptor.interface.bInterfaceSubClass=0x42;
	descriptor.interface.bInterfaceProtocol=0x01;
	descriptor.bulk_out.bLength=sizeof(descriptor.bulk_out);
	descriptor.bulk_out.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.bulk_out.bEndpointAddress=function->endpoints[0]->address;
	descriptor.bulk_out.bmAttributes=USB_ENDPOINT_XFER_BULK;
	descriptor.bulk_out.wMaxPacketSize=usb_cpu_to_le16(packet);
	descriptor.bulk_in=descriptor.bulk_out;
	descriptor.bulk_in.bEndpointAddress=function->endpoints[1]->address;
	memcpy(buffer,&descriptor,sizeof(descriptor));
	*length=sizeof(descriptor);
	return 0;
}
