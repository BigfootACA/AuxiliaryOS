/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_GADGET_COMPOSITE_H
#define _KERNEL_DRIVERS_USB_GADGET_COMPOSITE_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/usb/usb-composite.h>

#define USB_COMPOSITE_MAX_FUNCTIONS 16U
#define USB_COMPOSITE_CONTROL_SIZE 2048U

typedef struct usb_composite_state{
	usb_gadget*gadget;
	usb_request*control_request;
	usb_function functions[USB_COMPOSITE_MAX_FUNCTIONS];
	unsigned function_count;
	unsigned interface_count;
	uint8_t control_buffer[USB_COMPOSITE_CONTROL_SIZE];
	uint8_t configuration;
}usb_composite_state;

int usb_composite_select_drivers(const char *selection,
				const usb_function_driver **drivers, unsigned int *count);
extern int usb_composite_set_functions_until(const char*selection,uint64_t deadline,bool*restore_failed);
extern int usb_composite_add_superspeed_companions(void*buffer,size_t capacity,size_t*length);

extern int usb_composite_copy_descriptor(
	usb_composite_state*state,uint8_t type,uint8_t index,uint16_t language,
	void*buffer,size_t capacity,size_t*length
);

extern bool usb_composite_os_descriptor_present(const usb_composite_state*state);
extern size_t usb_composite_os_descriptor_length(const usb_composite_state*state);
extern int usb_composite_vendor_request(
	usb_composite_state*state,const usb_ctrlrequest*request,
	void*buffer,size_t capacity,size_t*length
);
extern int usb_composite_setup(usb_gadget*gadget,const usb_ctrlrequest*request);
extern int usb_composite_copy_os_string(
	uint16_t language,void*buffer,size_t capacity,size_t*length
);

#endif
