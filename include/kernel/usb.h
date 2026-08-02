/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Synchronous USB host, device and interface framework
 *
 */

#ifndef _KERNEL_USB_H
#define _KERNEL_USB_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/usb_ch9.h>
#ifdef __cplusplus
extern "C"{
#endif

#define USB_NAME_SIZE 64
#define USB_MAX_ADDRESS 127
#define USB_MAX_BUSES 64
#define USB_MAX_INTERFACES 32
#define USB_MAX_ALTSETTINGS 16
#define USB_MAX_ENDPOINTS 32
#define USB_MAX_CONFIG_SIZE 65535
#define USB_DEFAULT_TIMEOUT_MS 5000

#define USB_DEVICE_ID_MATCH_VENDOR       BIT(0)
#define USB_DEVICE_ID_MATCH_PRODUCT      BIT(1)
#define USB_DEVICE_ID_MATCH_DEV_LO       BIT(2)
#define USB_DEVICE_ID_MATCH_DEV_HI       BIT(3)
#define USB_DEVICE_ID_MATCH_DEV_CLASS    BIT(4)
#define USB_DEVICE_ID_MATCH_DEV_SUBCLASS BIT(5)
#define USB_DEVICE_ID_MATCH_DEV_PROTOCOL BIT(6)
#define USB_DEVICE_ID_MATCH_INT_CLASS    BIT(7)
#define USB_DEVICE_ID_MATCH_INT_SUBCLASS BIT(8)
#define USB_DEVICE_ID_MATCH_INT_PROTOCOL BIT(9)

#define USB_DEVICE(vendor,product) \
	.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_PRODUCT, \
	.idVendor=(vendor),.idProduct=(product)
#define USB_INTERFACE_INFO(cl,sc,pr) \
	.match_flags=USB_DEVICE_ID_MATCH_INT_CLASS|USB_DEVICE_ID_MATCH_INT_SUBCLASS|\
		USB_DEVICE_ID_MATCH_INT_PROTOCOL, \
	.bInterfaceClass=(cl),.bInterfaceSubClass=(sc),.bInterfaceProtocol=(pr)
#define USB_DEVICE_AND_INTERFACE_INFO(vendor,product,cl,sc,pr) \
	.idVendor=(vendor),.idProduct=(product), \
	.bInterfaceClass=(cl),.bInterfaceSubClass=(sc),.bInterfaceProtocol=(pr), \
	.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_PRODUCT|\
		USB_DEVICE_ID_MATCH_INT_CLASS|USB_DEVICE_ID_MATCH_INT_SUBCLASS|\
		USB_DEVICE_ID_MATCH_INT_PROTOCOL

typedef enum usb_speed usb_speed;
typedef enum usb_transfer_type usb_transfer_type;
typedef struct usb_bus usb_bus;
typedef struct usb_hcd usb_hcd;
typedef struct usb_hcd_ops usb_hcd_ops;
typedef struct usb_device usb_device;
typedef struct usb_endpoint usb_endpoint;
typedef struct usb_host_interface usb_host_interface;
typedef struct usb_interface usb_interface;
typedef struct usb_device_id usb_device_id;
typedef struct usb_driver usb_driver;
typedef struct usb_urb usb_urb;

enum usb_speed{
	USB_SPEED_UNKNOWN,
	USB_SPEED_LOW,
	USB_SPEED_FULL,
	USB_SPEED_HIGH,
	USB_SPEED_WIRELESS,
	USB_SPEED_SUPER,
	USB_SPEED_SUPER_PLUS,
};

enum usb_transfer_type{
	USB_TRANSFER_CONTROL,
	USB_TRANSFER_ISOCHRONOUS,
	USB_TRANSFER_BULK,
	USB_TRANSFER_INTERRUPT,
};

struct usb_endpoint{
	usb_endpoint_descriptor desc;
	usb_interface*interface;
	uint16_t max_packet_size;
};

struct usb_host_interface{
	usb_interface_descriptor desc;
	usb_endpoint*endpoints;
	unsigned num_endpoints;
	const uint8_t*raw;
	size_t raw_length;
};

struct usb_interface{
	usb_device*udev;
	uint8_t number;
	usb_host_interface*altsettings;
	unsigned num_altsettings;
	usb_host_interface*cur_altsetting;
	usb_driver*driver;
	const usb_device_id*id;
	void*claim_owner;
	void*data;
	usb_interface*next;
	bool registered;
	bool probing;
};

struct usb_device{
	char name[USB_NAME_SIZE];
	usb_bus*bus;
	usb_device*parent;
	unsigned port;
	uint8_t address;
	usb_speed speed;
	usb_device_descriptor descriptor;
	usb_config_descriptor config;
	uint8_t*config_blob;
	size_t config_length;
	uint8_t*raw_configurations;
	size_t raw_configurations_length;
	usb_interface*interfaces;
	unsigned num_interfaces;
	uint8_t configuration_value;
	void*data;
	usb_device*next;
	unsigned users;
	bool registered;
	bool unregistering;
	bool enumerating;
	bool address_reserved;
	bool allocated;
};

struct usb_bus{
	char name[USB_NAME_SIZE];
	int busnum;
	usb_hcd*hcd;
	uint64_t address_map[2];
	mutex enum_lock;
	bool registered;
};

typedef void(*usb_complete_fn)(usb_urb*urb);
struct usb_urb{
	usb_device*dev;
	usb_endpoint*endpoint;
	usb_transfer_type type;
	uint8_t endpoint_address;
	usb_ctrlrequest setup_packet;
	void*transfer_buffer;
	size_t transfer_buffer_length;
	size_t actual_length;
	unsigned interval;
	unsigned timeout_ms;
	int status;
	usb_complete_fn complete;
	void*context;
	bool allocated;
};

struct usb_hcd_ops{
	int(*start)(usb_hcd*hcd);
	void(*stop)(usb_hcd*hcd);
	int(*submit_urb)(usb_hcd*hcd,usb_urb*urb);
	int(*reset_device)(usb_hcd*hcd,usb_device*udev);
};

struct usb_hcd{
	usb_bus bus;
	const usb_hcd_ops*ops;
	struct device*dev;
	void*data;
	mutex io_lock;
	usb_hcd*next;
	bool started;
};

struct usb_device_id{
	uint32_t match_flags;
	uint16_t idVendor;
	uint16_t idProduct;
	uint16_t bcdDevice_lo;
	uint16_t bcdDevice_hi;
	uint8_t bDeviceClass;
	uint8_t bDeviceSubClass;
	uint8_t bDeviceProtocol;
	uint8_t bInterfaceClass;
	uint8_t bInterfaceSubClass;
	uint8_t bInterfaceProtocol;
	uintptr_t driver_info;
};

typedef int(*usb_probe_fn)(usb_interface*interface,const usb_device_id*id);
typedef void(*usb_disconnect_fn)(usb_interface*interface);
struct usb_driver{
	char name[USB_NAME_SIZE];
	const usb_device_id*id_table;
	usb_probe_fn probe;
	usb_disconnect_fn disconnect;
	usb_driver*next;
	bool registered;
};

extern int usb_register_hcd(usb_hcd*hcd);
extern int usb_unregister_hcd(usb_hcd*hcd);
extern usb_device*usb_alloc_device(usb_bus*bus,usb_device*parent,
	unsigned port,usb_speed speed);
extern void usb_free_device(usb_device*udev);
extern usb_device*usb_get_device(usb_device*udev);
extern void usb_put_device(usb_device*udev);
extern int usb_register_device(usb_device*udev);
extern int usb_unregister_device(usb_device*udev);
extern usb_device*usb_find_device(usb_bus*bus,uint8_t address);
extern int usb_register_driver(usb_driver*driver);
extern int usb_unregister_driver(usb_driver*driver);
extern int usb_claim_interface(usb_interface*interface,void*owner);
extern int usb_release_interface_claim(usb_interface*interface,void*owner);
extern const usb_device_id*usb_match_id(usb_interface*interface,
	const usb_device_id*ids);

extern int usb_parse_configuration(usb_device*udev,const void*data,size_t len);
extern void usb_release_configuration(usb_device*udev);
extern usb_interface*usb_find_interface(usb_device*udev,uint8_t number);
extern usb_host_interface*usb_find_altsetting(usb_interface*interface,uint8_t alt);
extern usb_endpoint*usb_find_endpoint(usb_device*udev,uint8_t address);
extern const void*usb_find_extra_descriptor(const usb_host_interface*alt,
	uint8_t type,unsigned index,size_t*length);
extern int usb_set_interface(usb_interface*interface,uint8_t alternate);

extern void usb_init_urb(usb_urb*urb);
extern usb_urb*usb_alloc_urb(void);
extern void usb_free_urb(usb_urb*urb);
extern void usb_fill_control_urb(usb_urb*urb,usb_device*udev,
	const usb_ctrlrequest*setup,void*data,size_t len,usb_complete_fn complete,
	void*context);
extern void usb_fill_bulk_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,
	void*data,size_t len,usb_complete_fn complete,void*context);
extern void usb_fill_int_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,
	void*data,size_t len,unsigned interval,usb_complete_fn complete,void*context);
extern int usb_submit_urb(usb_urb*urb);
extern int usb_control_msg(usb_device*udev,uint8_t request_type,uint8_t request,
	uint16_t value,uint16_t index,void*data,size_t len,size_t*actual);
extern int usb_bulk_msg(usb_device*udev,uint8_t endpoint,void*data,size_t len,
	size_t*actual);
extern int usb_interrupt_msg(usb_device*udev,uint8_t endpoint,void*data,
	size_t len,unsigned interval,size_t*actual);
extern int usb_get_descriptor(usb_device*udev,uint8_t type,uint8_t index,
	void*data,size_t len,size_t*actual);
extern int usb_set_configuration(usb_device*udev,uint8_t configuration);
extern int usb_clear_halt(usb_device*udev,uint8_t endpoint);
extern int usb_reset_device(usb_device*udev);

extern int usb_enumerate_device(usb_hcd*hcd,usb_device*parent,unsigned port,
	usb_speed speed,usb_device**out);
extern int usb_selftest(void);

header_func void usb_set_intfdata(usb_interface*interface,void*data){
	if(interface)interface->data=data;
}
header_func void*usb_get_intfdata(usb_interface*interface){
	return interface?interface->data:NULL;
}
header_func uint8_t usb_endpoint_type(const usb_endpoint*endpoint){
	return endpoint?endpoint->desc.bmAttributes&USB_ENDPOINT_XFERTYPE_MASK:0xff;
}
header_func bool usb_endpoint_dir_in(const usb_endpoint*endpoint){
	return endpoint&&(endpoint->desc.bEndpointAddress&USB_DIR_IN);
}

#ifdef __cplusplus
}
#endif
#endif
