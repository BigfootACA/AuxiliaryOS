/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_GADGET_CDC_NCM_H
#define _KERNEL_DRIVERS_USB_GADGET_CDC_NCM_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/net/netdevice.h>
#include<kernel/usb/usb-composite.h>

#define CDC_NCM_NTB_SIZE 16384U
#define CDC_NCM_MAX_FRAME 1514U
#define CDC_NCM_MAC_STRING 6U
#define CDC_NCM_NTH16_SIGNATURE UINT32_C(0x484d434e)
#define CDC_NCM_NDP16_SIGNATURE UINT32_C(0x304d434e)

typedef struct ncm_ntb_parameters{
	uint16_t wLength;
	uint16_t bmNtbFormatsSupported;
	uint32_t dwNtbInMaxSize;
	uint16_t wNdpInDivisor;
	uint16_t wNdpInPayloadRemainder;
	uint16_t wNdpInAlignment;
	uint16_t wReserved;
	uint32_t dwNtbOutMaxSize;
	uint16_t wNdpOutDivisor;
	uint16_t wNdpOutPayloadRemainder;
	uint16_t wNdpOutAlignment;
	uint16_t wNtbOutMaxDatagrams;
}cdecl_attr_packed ncm_ntb_parameters;

typedef struct cdc_ncm_state{
	usb_function*function;
	net_device*netdev;
	usb_request*notification_request;
	usb_request*out_request;
	usb_request*in_request;
	usb_endpoint_descriptor notification_descriptor;
	usb_endpoint_descriptor out_descriptor;
	usb_endpoint_descriptor in_descriptor;
	ncm_ntb_parameters parameters;
	char host_mac[13];
	uint8_t notification[8];
	uint8_t control_buffer[8];
	uint8_t out_buffer[CDC_NCM_NTB_SIZE];
	uint8_t in_buffer[CDC_NCM_NTB_SIZE];
	uint32_t ntb_input_size;
	uint16_t max_datagram_size;
	uint16_t sequence;
	uint16_t packet_filter;
	uint8_t control_request;
	bool configured;
	bool data_enabled;
	bool tx_busy;
}cdc_ncm_state;

extern int cdc_ncm_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
);
extern int cdc_ncm_build_ntb(
	cdc_ncm_state*state,const void*frame,size_t frame_length,size_t*ntb_length
);
extern int cdc_ncm_receive_ntb(cdc_ncm_state*state,const void*buffer,size_t length);

#endif
