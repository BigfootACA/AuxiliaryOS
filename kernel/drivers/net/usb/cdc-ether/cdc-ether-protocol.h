/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * USB CDC Ethernet functional descriptors and requests.
 */

#ifndef _KERNEL_DRIVERS_NET_USB_CDC_ETHER_PROTOCOL_H
#define _KERNEL_DRIVERS_NET_USB_CDC_ETHER_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>

#define USB_CDC_SUBCLASS_ETHERNET 0x06
#define USB_CDC_PROTOCOL_NONE     0x00

#define USB_DT_CS_INTERFACE 0x24

#define USB_CDC_HEADER_TYPE   0x00
#define USB_CDC_UNION_TYPE    0x06
#define USB_CDC_ETHERNET_TYPE 0x0f

#define USB_CDC_SET_ETHERNET_PACKET_FILTER 0x43

#define USB_CDC_PACKET_TYPE_PROMISCUOUS  BIT(0)
#define USB_CDC_PACKET_TYPE_ALL_MULTICAST BIT(1)
#define USB_CDC_PACKET_TYPE_DIRECTED     BIT(2)
#define USB_CDC_PACKET_TYPE_BROADCAST    BIT(3)
#define USB_CDC_PACKET_TYPE_MULTICAST    BIT(4)

typedef struct usb_cdc_header_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubtype;
	uint16_t bcdCDC;
}cdecl_attr_packed usb_cdc_header_descriptor;

typedef struct usb_cdc_union_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubtype;
	uint8_t bMasterInterface0;
	uint8_t bSlaveInterface0;
}cdecl_attr_packed usb_cdc_union_descriptor;

typedef struct usb_cdc_ethernet_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubtype;
	uint8_t iMACAddress;
	uint32_t bmEthernetStatistics;
	uint16_t wMaxSegmentSize;
	uint16_t wNumberMCFilters;
	uint8_t bNumberPowerFilters;
}cdecl_attr_packed usb_cdc_ethernet_descriptor;

static_assert(sizeof(usb_cdc_header_descriptor)==5,"USB CDC header descriptor size mismatch");
static_assert(sizeof(usb_cdc_union_descriptor)==5,"USB CDC union descriptor size mismatch");
static_assert(sizeof(usb_cdc_ethernet_descriptor)==13,"USB CDC Ethernet descriptor size mismatch");

#endif
