/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Common USB device, interface, driver and role-switch definitions.
 */

#ifndef _KERNEL_USB_COMMON_H
#define _KERNEL_USB_COMMON_H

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
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb_ch9.h>

#ifdef __cplusplus
extern "C"{
#endif

#define USB_NAME_SIZE 64
#define USB_MAX_ADDRESS 127
#define USB_MAX_BUSES 64
#define USB_MAX_INTERFACES 32
#define USB_MAX_ALTSETTINGS 16
#define USB_MAX_ENDPOINTS 32
#define USB_MAX_STREAMS 256
#define USB_MAX_ISO_PACKETS 1024
#define USB_MAX_CONFIG_SIZE 65535
#define USB_DEFAULT_TIMEOUT_MS 5000
#define USB_NO_TIMEOUT         UINT_MAX
#define USB_SHORT_NOT_OK BIT(0)
#define USB_ISO_ASAP     BIT(1)
#define USB_ZERO_PACKET  BIT(6)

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
	.idVendor=(vendor), \
	.idProduct=(product)
#define USB_INTERFACE_INFO(cl,sc,pr) \
	.match_flags=USB_DEVICE_ID_MATCH_INT_CLASS|USB_DEVICE_ID_MATCH_INT_SUBCLASS|USB_DEVICE_ID_MATCH_INT_PROTOCOL, \
	.bInterfaceClass=(cl), \
	.bInterfaceSubClass=(sc), \
	.bInterfaceProtocol=(pr)
#define USB_DEVICE_AND_INTERFACE_INFO(vendor,product,cl,sc,pr) \
	.idVendor=(vendor), \
	.idProduct=(product), \
	.bInterfaceClass=(cl), \
	.bInterfaceSubClass=(sc), \
	.bInterfaceProtocol=(pr), \
	.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_PRODUCT|USB_DEVICE_ID_MATCH_INT_CLASS|\
		USB_DEVICE_ID_MATCH_INT_SUBCLASS|USB_DEVICE_ID_MATCH_INT_PROTOCOL
#define USB_VENDOR_AND_INTERFACE_INFO(vendor,cl,sc,pr) \
	.idVendor=(vendor), \
	.bInterfaceClass=(cl), \
	.bInterfaceSubClass=(sc), \
	.bInterfaceProtocol=(pr), \
	.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_INT_CLASS|USB_DEVICE_ID_MATCH_INT_SUBCLASS|USB_DEVICE_ID_MATCH_INT_PROTOCOL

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
typedef struct usb_iso_packet_descriptor usb_iso_packet_descriptor;
typedef struct usb_role_switch usb_role_switch;
typedef struct usb_role_switch_desc usb_role_switch_desc;
typedef struct usb_request usb_request;
typedef struct usb_ep usb_ep;
typedef struct usb_ep_ops usb_ep_ops;
typedef struct usb_ep_caps usb_ep_caps;
typedef struct usb_gadget usb_gadget;
typedef struct usb_gadget_ops usb_gadget_ops;
typedef struct usb_gadget_driver usb_gadget_driver;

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

typedef enum usb_role{
	USB_ROLE_NONE,
	USB_ROLE_HOST,
	USB_ROLE_DEVICE,
}usb_role;

typedef int(*usb_role_switch_set_fn)(usb_role_switch*sw,usb_role role);
typedef usb_role(*usb_role_switch_get_fn)(usb_role_switch*sw);
/* -1 disconnected/unknown, 0 normal CC orientation, 1 reversed. */
typedef int(*usb_role_switch_orientation_fn)(usb_role_switch*sw);

struct usb_role_switch_desc{
	const char*name;
	usb_role_switch_set_fn set;
	usb_role_switch_get_fn get;
	usb_role_switch_orientation_fn get_orientation;
	void*driver_data;
};

struct usb_endpoint{
	usb_endpoint_descriptor desc;
	usb_ss_endpoint_comp_descriptor ss_comp;
	usb_interface*interface;
	const uint8_t*extra;
	size_t extra_length;
	unsigned streams;
	uint16_t max_packet_size;
	bool has_ss_companion;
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
	uint32_t model_id;
	usb_device_descriptor descriptor;
	uint8_t*bos_blob;
	size_t bos_length;
	const usb_ssp_cap_descriptor*ssp_cap;
	unsigned ssp_attr_count;
	usb_config_descriptor config;
	uint8_t*config_blob;
	size_t config_length;
	uint8_t*raw_configurations;
	size_t raw_configurations_length;
	usb_interface*interfaces;
	unsigned num_interfaces;
	uint8_t configuration_value;
	int string_langid;
	void*data;
	void*hcd_data;
	usb_device*next;
	unsigned users;
	unsigned submitters;
	unsigned configuration_readers;
	task*configuration_reader_owner;
	task*configuration_owner;
	task*reset_owner;
	bool registered;
	bool unregistering;
	bool enumerating;
	bool configuring;
	bool admission_blocked;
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
typedef int(*usb_reset_prepare_fn)(usb_interface*interface);
typedef int(*usb_reset_complete_fn)(usb_interface*interface,int status);
struct usb_driver{
	char name[USB_NAME_SIZE];
	const usb_device_id*id_table;
	usb_probe_fn probe;
	usb_disconnect_fn disconnect;
	/* Called before an orderly unbind stops transfers; optional. */
	usb_disconnect_fn pre_disconnect;
	usb_reset_prepare_fn reset_prepare;
	usb_reset_complete_fn reset_complete;
	usb_driver*next;
	bool registered;
	bool unregistering;
	bool fallback;
};

extern int usb_register_driver(usb_driver*driver);
extern int usb_unregister_driver(usb_driver*driver);
extern int usb_claim_interface(usb_interface*interface,void*owner);
extern int usb_release_interface_claim(usb_interface*interface,void*owner);
extern const usb_device_id*usb_match_id(usb_interface*interface,const usb_device_id*ids);
extern int usb_parse_configuration(usb_device*udev,const void*data,size_t len);
extern void usb_release_configuration(usb_device*udev);
extern usb_interface*usb_find_interface(usb_device*udev,uint8_t number);
extern usb_host_interface*usb_find_altsetting(usb_interface*interface,uint8_t alt);
extern usb_endpoint*usb_find_endpoint(usb_device*udev,uint8_t address);
extern const void*usb_find_extra_descriptor(const usb_host_interface*alt,uint8_t type,unsigned index,size_t*length);
extern int usb_set_interface(usb_interface*interface,uint8_t alternate);
extern int usb_set_interface_in_probe(usb_interface*interface,uint8_t alternate,usb_interface*probe_interface);

/* Return a positive error code; *out is NULL on failure. */
extern int usb_role_switch_register(device*provider,const usb_role_switch_desc*desc,usb_role_switch**out);
extern void usb_role_switch_unregister(usb_role_switch*sw);
extern usb_role_switch*usb_role_switch_get(device*consumer);
extern void usb_role_switch_put(usb_role_switch*sw);
extern int usb_role_switch_set_role(usb_role_switch*sw,usb_role role);
extern usb_role usb_role_switch_get_role(usb_role_switch*sw);
extern int usb_role_switch_get_orientation(usb_role_switch*sw);
extern void usb_role_switch_set_drvdata(usb_role_switch*sw,void*data);
extern void*usb_role_switch_get_drvdata(usb_role_switch*sw);
extern const char*usb_role_string(usb_role role);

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
