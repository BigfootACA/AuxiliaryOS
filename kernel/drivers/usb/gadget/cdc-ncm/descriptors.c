/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/usb/usb-composite.h>
#include"ncm.h"

#define USB_DT_INTERFACE_ASSOCIATION 0x0b
#define USB_DT_CS_INTERFACE 0x24
#define USB_CDC_HEADER_TYPE 0x00
#define USB_CDC_UNION_TYPE 0x06
#define USB_CDC_ETHERNET_TYPE 0x0f
#define USB_CDC_NCM_TYPE 0x1a

typedef struct ncm_association_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bFirstInterface;
	uint8_t bInterfaceCount;
	uint8_t bFunctionClass;
	uint8_t bFunctionSubClass;
	uint8_t bFunctionProtocol;
	uint8_t iFunction;
}cdecl_attr_packed ncm_association_descriptor;

typedef struct ncm_header_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint16_t bcdCDC;
}cdecl_attr_packed ncm_header_descriptor;

typedef struct ncm_union_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t bMasterInterface0;
	uint8_t bSlaveInterface0;
}cdecl_attr_packed ncm_union_descriptor;

typedef struct ncm_ethernet_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint8_t iMACAddress;
	uint32_t bmEthernetStatistics;
	uint16_t wMaxSegmentSize;
	uint16_t wNumberMCFilters;
	uint8_t bNumberPowerFilters;
}cdecl_attr_packed ncm_ethernet_descriptor;

typedef struct ncm_functional_descriptor{
	uint8_t bFunctionLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubType;
	uint16_t bcdNcmVersion;
	uint8_t bmNetworkCapabilities;
}cdecl_attr_packed ncm_functional_descriptor;

typedef struct ncm_descriptors{
	ncm_association_descriptor association;
	usb_interface_descriptor control_interface;
	ncm_header_descriptor header;
	ncm_union_descriptor function_union;
	ncm_ethernet_descriptor ethernet;
	ncm_functional_descriptor ncm;
	usb_endpoint_descriptor notification;
	usb_interface_descriptor data_idle;
	usb_interface_descriptor data_active;
	usb_endpoint_descriptor bulk_out;
	usb_endpoint_descriptor bulk_in;
}cdecl_attr_packed ncm_descriptors;

static_assert(sizeof(ncm_descriptors)==85,"CDC NCM descriptor size mismatch");

int cdc_ncm_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
){
	ncm_descriptors descriptor;
	uint8_t control,data;
	uint16_t packet;
	if(unlikely(!function||!buffer||!length))return EINVAL;
	if(capacity<sizeof(descriptor))return ENOSPC;
	if(other_speed)speed=speed==USB_SPEED_HIGH?USB_SPEED_FULL:USB_SPEED_HIGH;
	packet=speed>=USB_SPEED_SUPER?1024U:speed==USB_SPEED_HIGH?512U:64U;
	control=usb_function_interface(function,0);
	data=usb_function_interface(function,1);
	memzero(&descriptor,sizeof(descriptor));
	descriptor.association.bLength=sizeof(descriptor.association);
	descriptor.association.bDescriptorType=USB_DT_INTERFACE_ASSOCIATION;
	descriptor.association.bFirstInterface=control;
	descriptor.association.bInterfaceCount=2;
	descriptor.association.bFunctionClass=USB_CLASS_COMM;
	descriptor.association.bFunctionSubClass=0x0d;
	descriptor.association.bFunctionProtocol=0;
	descriptor.control_interface.bLength=sizeof(descriptor.control_interface);
	descriptor.control_interface.bDescriptorType=USB_DT_INTERFACE;
	descriptor.control_interface.bInterfaceNumber=control;
	descriptor.control_interface.bNumEndpoints=1;
	descriptor.control_interface.bInterfaceClass=USB_CLASS_COMM;
	descriptor.control_interface.bInterfaceSubClass=0x0d;
	descriptor.header.bFunctionLength=sizeof(descriptor.header);
	descriptor.header.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.header.bDescriptorSubType=USB_CDC_HEADER_TYPE;
	descriptor.header.bcdCDC=usb_cpu_to_le16(0x0120);
	descriptor.function_union.bFunctionLength=sizeof(descriptor.function_union);
	descriptor.function_union.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.function_union.bDescriptorSubType=USB_CDC_UNION_TYPE;
	descriptor.function_union.bMasterInterface0=control;
	descriptor.function_union.bSlaveInterface0=data;
	descriptor.ethernet.bFunctionLength=sizeof(descriptor.ethernet);
	descriptor.ethernet.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.ethernet.bDescriptorSubType=USB_CDC_ETHERNET_TYPE;
	descriptor.ethernet.iMACAddress=CDC_NCM_MAC_STRING;
	descriptor.ethernet.wMaxSegmentSize=usb_cpu_to_le16(CDC_NCM_MAX_FRAME);
	descriptor.ncm.bFunctionLength=sizeof(descriptor.ncm);
	descriptor.ncm.bDescriptorType=USB_DT_CS_INTERFACE;
	descriptor.ncm.bDescriptorSubType=USB_CDC_NCM_TYPE;
	descriptor.ncm.bcdNcmVersion=usb_cpu_to_le16(0x0100);
	descriptor.ncm.bmNetworkCapabilities=0;
	descriptor.notification.bLength=sizeof(descriptor.notification);
	descriptor.notification.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.notification.bEndpointAddress=function->endpoints[0]->address;
	descriptor.notification.bmAttributes=USB_ENDPOINT_XFER_INT;
	descriptor.notification.wMaxPacketSize=usb_cpu_to_le16(16);
	descriptor.notification.bInterval=speed>=USB_SPEED_HIGH?9:10;
	descriptor.data_idle.bLength=sizeof(descriptor.data_idle);
	descriptor.data_idle.bDescriptorType=USB_DT_INTERFACE;
	descriptor.data_idle.bInterfaceNumber=data;
	descriptor.data_idle.bAlternateSetting=0;
	descriptor.data_idle.bNumEndpoints=0;
	descriptor.data_idle.bInterfaceClass=USB_CLASS_CDC_DATA;
	descriptor.data_idle.bInterfaceProtocol=1;
	descriptor.data_active=descriptor.data_idle;
	descriptor.data_active.bAlternateSetting=1;
	descriptor.data_active.bNumEndpoints=2;
	descriptor.bulk_out.bLength=sizeof(descriptor.bulk_out);
	descriptor.bulk_out.bDescriptorType=USB_DT_ENDPOINT;
	descriptor.bulk_out.bEndpointAddress=function->endpoints[1]->address;
	descriptor.bulk_out.bmAttributes=USB_ENDPOINT_XFER_BULK;
	descriptor.bulk_out.wMaxPacketSize=usb_cpu_to_le16(packet);
	descriptor.bulk_in=descriptor.bulk_out;
	descriptor.bulk_in.bEndpointAddress=function->endpoints[2]->address;
	memcpy(buffer,&descriptor,sizeof(descriptor));
	*length=sizeof(descriptor);
	return 0;
}
