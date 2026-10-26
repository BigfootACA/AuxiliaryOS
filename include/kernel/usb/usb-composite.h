/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_USB_COMPOSITE_H
#define _KERNEL_USB_COMPOSITE_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/usb/usb.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

#define USB_FUNCTION_MAX_ENDPOINTS 8U

typedef struct usb_function usb_function;
typedef struct usb_function_driver usb_function_driver;
typedef struct usb_function_endpoint usb_function_endpoint;
typedef struct usb_os_descriptor usb_os_descriptor;

struct usb_function_endpoint{
	uint8_t direction;
	uint8_t type;
};

struct usb_os_descriptor{
	const char*compatible_id;
	const char*sub_compatible_id;
	const char*interface_guid;
};

struct usb_function_driver{
	const char*name;
	unsigned order;
	unsigned interface_count;
	const usb_function_endpoint*endpoints;
	unsigned endpoint_count;
	const usb_os_descriptor*os;
	int(*bind)(usb_function*function);
	void(*unbind)(usb_function*function);
	int(*describe)(
		usb_function*function,usb_speed speed,bool other_speed,
		void*buffer,size_t capacity,size_t*length
	);
	int(*setup)(usb_function*function,const usb_ctrlrequest*request);
	int(*set_configuration)(usb_function*function,uint8_t configuration);
	int(*set_interface)(usb_function*function,uint8_t interface,uint8_t alternate);
	const char*(*get_string)(usb_function*function,uint8_t index);
	void(*disconnect)(usb_function*function);
	void(*reset)(usb_function*function);
};

struct usb_function{
	const usb_function_driver*driver;
	usb_gadget*gadget;
	void*private;
	usb_ep*endpoints[USB_FUNCTION_MAX_ENDPOINTS];
	uint8_t first_interface;
	unsigned endpoint_count;
	bool bound;
};

extern uint8_t usb_function_interface(const usb_function*function,unsigned relative);
extern int usb_composite_ep0_queue(
	usb_function*function,void*buffer,size_t length,
	usb_request_complete_fn complete,void*context
);

#define REGISTER_USB_FUNCTION(_name,_driver) \
	INITDATA(_name,INITDATA_USB_FUNCTION,_driver)

#endif
