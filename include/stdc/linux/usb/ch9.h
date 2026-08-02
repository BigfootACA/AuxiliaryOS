/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * USB Chapter 9 definitions exposed by the Linux userspace ABI.
 */

#ifndef _UAPI_LINUX_USB_CH9_H
#define _UAPI_LINUX_USB_CH9_H

#include<assert.h>
#include<linux/types.h>

#define USB_DIR_OUT 0x00
#define USB_DIR_IN  0x80

#define USB_TYPE_MASK     (0x03<<5)
#define USB_TYPE_STANDARD (0x00<<5)
#define USB_TYPE_CLASS    (0x01<<5)
#define USB_TYPE_VENDOR   (0x02<<5)
#define USB_TYPE_RESERVED (0x03<<5)

#define USB_RECIP_MASK      0x1f
#define USB_RECIP_DEVICE    0x00
#define USB_RECIP_INTERFACE 0x01
#define USB_RECIP_ENDPOINT  0x02
#define USB_RECIP_OTHER     0x03

#define USB_REQ_GET_STATUS        0x00
#define USB_REQ_CLEAR_FEATURE     0x01
#define USB_REQ_SET_FEATURE       0x03
#define USB_REQ_SET_ADDRESS       0x05
#define USB_REQ_GET_DESCRIPTOR    0x06
#define USB_REQ_SET_DESCRIPTOR    0x07
#define USB_REQ_GET_CONFIGURATION 0x08
#define USB_REQ_SET_CONFIGURATION 0x09
#define USB_REQ_GET_INTERFACE     0x0a
#define USB_REQ_SET_INTERFACE     0x0b
#define USB_REQ_SYNCH_FRAME       0x0c

#define USB_ENDPOINT_HALT         0x00

#define USB_DT_DEVICE               0x01
#define USB_DT_CONFIG               0x02
#define USB_DT_STRING               0x03
#define USB_DT_INTERFACE            0x04
#define USB_DT_ENDPOINT             0x05
#define USB_DT_DEVICE_QUALIFIER     0x06
#define USB_DT_OTHER_SPEED_CONFIG   0x07
#define USB_DT_INTERFACE_POWER      0x08
#define USB_DT_OTG                  0x09
#define USB_DT_DEBUG                0x0a
#define USB_DT_INTERFACE_ASSOCIATION 0x0b
#define USB_DT_BOS                  0x0f
#define USB_DT_DEVICE_CAPABILITY    0x10
#define USB_DT_HID                  0x21
#define USB_DT_REPORT               0x22
#define USB_DT_PHYSICAL             0x23
#define USB_DT_SS_ENDPOINT_COMP     0x30

#define USB_CLASS_PER_INTERFACE 0x00
#define USB_CLASS_AUDIO         0x01
#define USB_CLASS_COMM          0x02
#define USB_CLASS_HID           0x03
#define USB_CLASS_PHYSICAL      0x05
#define USB_CLASS_STILL_IMAGE   0x06
#define USB_CLASS_PRINTER       0x07
#define USB_CLASS_MASS_STORAGE  0x08
#define USB_CLASS_HUB           0x09
#define USB_CLASS_CDC_DATA      0x0a
#define USB_CLASS_SMART_CARD    0x0b
#define USB_CLASS_VIDEO         0x0e
#define USB_CLASS_WIRELESS_CONTROLLER 0xe0
#define USB_CLASS_MISC          0xef
#define USB_CLASS_VENDOR_SPEC   0xff

#define USB_ENDPOINT_NUMBER_MASK   0x0f
#define USB_ENDPOINT_DIR_MASK      0x80
#define USB_ENDPOINT_XFERTYPE_MASK 0x03
#define USB_ENDPOINT_XFER_CONTROL  0x00
#define USB_ENDPOINT_XFER_ISOC     0x01
#define USB_ENDPOINT_XFER_BULK     0x02
#define USB_ENDPOINT_XFER_INT      0x03

#define USB_CONFIG_ATT_ONE       (1<<7)
#define USB_CONFIG_ATT_SELFPOWER (1<<6)
#define USB_CONFIG_ATT_WAKEUP    (1<<5)

enum usb_device_speed{
	USB_SPEED_UNKNOWN=0,
	USB_SPEED_LOW,
	USB_SPEED_FULL,
	USB_SPEED_HIGH,
	USB_SPEED_WIRELESS,
	USB_SPEED_SUPER,
	USB_SPEED_SUPER_PLUS,
};

struct usb_ctrlrequest{
	__u8 bRequestType;
	__u8 bRequest;
	__le16 wValue;
	__le16 wIndex;
	__le16 wLength;
}__attribute__((packed));

struct usb_descriptor_header{
	__u8 bLength;
	__u8 bDescriptorType;
}__attribute__((packed));

struct usb_device_descriptor{
	__u8 bLength;
	__u8 bDescriptorType;
	__le16 bcdUSB;
	__u8 bDeviceClass;
	__u8 bDeviceSubClass;
	__u8 bDeviceProtocol;
	__u8 bMaxPacketSize0;
	__le16 idVendor;
	__le16 idProduct;
	__le16 bcdDevice;
	__u8 iManufacturer;
	__u8 iProduct;
	__u8 iSerialNumber;
	__u8 bNumConfigurations;
}__attribute__((packed));

struct usb_config_descriptor{
	__u8 bLength;
	__u8 bDescriptorType;
	__le16 wTotalLength;
	__u8 bNumInterfaces;
	__u8 bConfigurationValue;
	__u8 iConfiguration;
	__u8 bmAttributes;
	__u8 bMaxPower;
}__attribute__((packed));

struct usb_interface_descriptor{
	__u8 bLength;
	__u8 bDescriptorType;
	__u8 bInterfaceNumber;
	__u8 bAlternateSetting;
	__u8 bNumEndpoints;
	__u8 bInterfaceClass;
	__u8 bInterfaceSubClass;
	__u8 bInterfaceProtocol;
	__u8 iInterface;
}__attribute__((packed));

struct usb_endpoint_descriptor{
	__u8 bLength;
	__u8 bDescriptorType;
	__u8 bEndpointAddress;
	__u8 bmAttributes;
	__le16 wMaxPacketSize;
	__u8 bInterval;
}__attribute__((packed));

static_assert(sizeof(struct usb_ctrlrequest)==8,"USB control request size mismatch");
static_assert(sizeof(struct usb_device_descriptor)==18,"USB device descriptor size mismatch");
static_assert(sizeof(struct usb_config_descriptor)==9,"USB config descriptor size mismatch");
static_assert(sizeof(struct usb_interface_descriptor)==9,"USB interface descriptor size mismatch");
static_assert(sizeof(struct usb_endpoint_descriptor)==7,"USB endpoint descriptor size mismatch");

#endif
