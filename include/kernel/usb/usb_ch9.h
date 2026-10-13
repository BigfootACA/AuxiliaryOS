/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * USB 2.0 Chapter 9 protocol definitions
 *
 */

#ifndef _KERNEL_USB_CH9_H
#define _KERNEL_USB_CH9_H
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

#define USB_DIR_OUT                 0x00
#define USB_DIR_IN                  0x80
#define USB_ENDPOINT_NUMBER_MASK    0x0f
#define USB_ENDPOINT_DIR_MASK       0x80

#define USB_TYPE_MASK               (0x03<<5)
#define USB_TYPE_STANDARD           (0x00<<5)
#define USB_TYPE_CLASS              (0x01<<5)
#define USB_TYPE_VENDOR             (0x02<<5)
#define USB_RECIP_MASK              0x1f
#define USB_RECIP_DEVICE            0x00
#define USB_RECIP_INTERFACE         0x01
#define USB_RECIP_ENDPOINT          0x02
#define USB_RECIP_OTHER             0x03

#define USB_REQ_GET_STATUS          0x00
#define USB_REQ_CLEAR_FEATURE       0x01
#define USB_REQ_SET_FEATURE         0x03
#define USB_REQ_SET_ADDRESS         0x05
#define USB_REQ_GET_DESCRIPTOR      0x06
#define USB_REQ_SET_DESCRIPTOR      0x07
#define USB_REQ_GET_CONFIGURATION   0x08
#define USB_REQ_SET_CONFIGURATION   0x09
#define USB_REQ_GET_INTERFACE       0x0a
#define USB_REQ_SET_INTERFACE       0x0b
#define USB_REQ_SYNCH_FRAME         0x0c
#define USB_REQ_SET_HUB_DEPTH       0x0c
#define USB_REQ_SET_SEL             0x30
#define USB_REQ_SET_ISOCH_DELAY     0x31

#define USB_ENDPOINT_HALT           0x00

#define USB_DEVICE_SELF_POWERED     0x00
#define USB_DEVICE_REMOTE_WAKEUP    0x01
#define USB_DEVICE_TEST_MODE        0x02
#define USB_DEVICE_B_HNP_ENABLE     0x03
#define USB_DEVICE_A_HNP_SUPPORT    0x04
#define USB_DEVICE_A_ALT_HNP_SUPPORT 0x05
#define USB_DEVICE_DEBUG_MODE       0x06
#define USB_DEVICE_U1_ENABLE        0x30
#define USB_DEVICE_U2_ENABLE        0x31
#define USB_DEVICE_LTM_ENABLE       0x32

#define USB_INTRF_FUNC_SUSPEND      0x00
#define USB_INTRF_FUNC_SUSPEND_LP   BIT(0)
#define USB_INTRF_FUNC_SUSPEND_RW   BIT(1)

#define USB_DEV_STAT_SELF_POWERED   0
#define USB_DEV_STAT_REMOTE_WAKEUP  1
#define USB_DEV_STAT_U1_ENABLED     2
#define USB_DEV_STAT_U2_ENABLED     3
#define USB_DEV_STAT_LTM_ENABLED    4

#define USB_TEST_J                  1
#define USB_TEST_K                  2
#define USB_TEST_SE0_NAK            3
#define USB_TEST_PACKET             4
#define USB_TEST_FORCE_ENABLE       5

#define USB_DT_DEVICE               0x01
#define USB_DT_CONFIG               0x02
#define USB_DT_STRING               0x03
#define USB_DT_INTERFACE            0x04
#define USB_DT_ENDPOINT             0x05
#define USB_DT_DEVICE_QUALIFIER     0x06
#define USB_DT_OTHER_SPEED_CONFIG   0x07
#define USB_DT_INTERFACE_POWER      0x08
#define USB_DT_BOS                  0x0f
#define USB_DT_DEVICE_CAPABILITY    0x10
#define USB_DT_HID                  0x21
#define USB_DT_REPORT               0x22
#define USB_DT_PHYSICAL             0x23
#define USB_DT_PIPE_USAGE           0x24
#define USB_DT_SS_ENDPOINT_COMP     0x30
#define USB_DT_HUB                  0x29
#define USB_DT_SS_HUB               0x2a

#define USB_SSP_CAP_TYPE                    0x0a
#define USB_SSP_SUBLINK_SPEED_ATTRIBS       0x1fU
#define USB_SSP_SUBLINK_SPEED_SSID          0x0fU
#define USB_SSP_SUBLINK_SPEED_LSE           (0x03U<<4)
#define USB_SSP_SUBLINK_SPEED_LSE_GBPS      3U
#define USB_SSP_SUBLINK_SPEED_ST            (0x03U<<6)
#define USB_SSP_SUBLINK_SPEED_ST_ASYM_RX    1U
#define USB_SSP_SUBLINK_SPEED_ST_ASYM_TX    3U
#define USB_SSP_SUBLINK_SPEED_LP            (0x03U<<14)
#define USB_SSP_SUBLINK_SPEED_LP_SSP        1U
#define USB_SSP_SUBLINK_SPEED_LSM           (0xffU<<16)
#define USB_DT_USB_SSP_CAP_BASE_SIZE        12U
#define USB_DT_USB_SSP_CAP_SIZE(ssac)       (USB_DT_USB_SSP_CAP_BASE_SIZE+((ssac)+1U)*4U)

#define USB_PORT_FEAT_CONNECTION       0
#define USB_PORT_FEAT_ENABLE           1
#define USB_PORT_FEAT_SUSPEND          2
#define USB_PORT_FEAT_OVER_CURRENT     3
#define USB_PORT_FEAT_RESET            4
#define USB_PORT_FEAT_POWER            8
#define USB_PORT_FEAT_C_CONNECTION     16
#define USB_PORT_FEAT_C_ENABLE         17
#define USB_PORT_FEAT_C_SUSPEND        18
#define USB_PORT_FEAT_C_OVER_CURRENT   19
#define USB_PORT_FEAT_C_RESET          20
#define USB_PORT_FEAT_C_PORT_LINK_STATE 25
#define USB_PORT_FEAT_C_PORT_CONFIG_ERROR 26
#define USB_PORT_FEAT_C_BH_PORT_RESET  29

#define USB_PORT_STAT_CONNECTION       0x0001
#define USB_PORT_STAT_ENABLE           0x0002
#define USB_PORT_STAT_SUSPEND          0x0004
#define USB_PORT_STAT_OVERCURRENT      0x0008
#define USB_PORT_STAT_RESET            0x0010
#define USB_PORT_STAT_POWER            0x0100
#define USB_PORT_STAT_LOW_SPEED        0x0200
#define USB_PORT_STAT_HIGH_SPEED       0x0400
#define USB_PORT_STAT_C_CONNECTION     0x0001
#define USB_PORT_STAT_C_ENABLE         0x0002
#define USB_PORT_STAT_C_SUSPEND        0x0004
#define USB_PORT_STAT_C_OVERCURRENT    0x0008
#define USB_PORT_STAT_C_RESET          0x0010
#define USB_PORT_STAT_C_BH_RESET       0x0020
#define USB_PORT_STAT_C_LINK_STATE     0x0040
#define USB_PORT_STAT_C_CONFIG_ERROR   0x0080

#define USB_CLASS_PER_INTERFACE     0x00
#define USB_CLASS_AUDIO             0x01
#define USB_CLASS_COMM              0x02
#define USB_CLASS_HID               0x03
#define USB_CLASS_PHYSICAL          0x05
#define USB_CLASS_STILL_IMAGE       0x06
#define USB_CLASS_PRINTER           0x07
#define USB_CLASS_MASS_STORAGE      0x08
#define USB_CLASS_HUB               0x09
#define USB_CLASS_CDC_DATA          0x0a
#define USB_CLASS_SMART_CARD        0x0b
#define USB_CLASS_VIDEO             0x0e
#define USB_CLASS_WIRELESS_CONTROLLER 0xe0
#define USB_CLASS_MISC              0xef
#define USB_CLASS_VENDOR_SPEC       0xff

#define USB_INTERFACE_SUBCLASS_BOOT 0x01
#define USB_INTERFACE_PROTOCOL_KEYBOARD 0x01
#define USB_INTERFACE_PROTOCOL_MOUSE    0x02

#define USB_ENDPOINT_XFERTYPE_MASK  0x03
#define USB_ENDPOINT_XFER_CONTROL   0x00
#define USB_ENDPOINT_XFER_ISOC      0x01
#define USB_ENDPOINT_XFER_BULK      0x02
#define USB_ENDPOINT_XFER_INT       0x03

#define USB_CONFIG_ATT_ONE          BIT(7)
#define USB_CONFIG_ATT_SELFPOWER    BIT(6)
#define USB_CONFIG_ATT_WAKEUP       BIT(5)

typedef enum usb_device_state{
	USB_STATE_NOTATTACHED,
	USB_STATE_ATTACHED,
	USB_STATE_POWERED,
	USB_STATE_RECONNECTING,
	USB_STATE_UNAUTHENTICATED,
	USB_STATE_DEFAULT,
	USB_STATE_ADDRESS,
	USB_STATE_CONFIGURED,
	USB_STATE_SUSPENDED,
}usb_device_state;

typedef struct usb_ctrlrequest usb_ctrlrequest;
typedef struct usb_descriptor_header usb_descriptor_header;
typedef struct usb_device_descriptor usb_device_descriptor;
typedef struct usb_config_descriptor usb_config_descriptor;
typedef struct usb_interface_descriptor usb_interface_descriptor;
typedef struct usb_endpoint_descriptor usb_endpoint_descriptor;
typedef struct usb_ss_endpoint_comp_descriptor usb_ss_endpoint_comp_descriptor;
typedef struct usb_bos_descriptor usb_bos_descriptor;
typedef struct usb_dev_cap_header usb_dev_cap_header;
typedef struct usb_ssp_cap_descriptor usb_ssp_cap_descriptor;

struct usb_ctrlrequest{
	uint8_t bRequestType;
	uint8_t bRequest;
	uint16_t wValue;
	uint16_t wIndex;
	uint16_t wLength;
}cdecl_attr_packed;

struct usb_descriptor_header{
	uint8_t bLength;
	uint8_t bDescriptorType;
}cdecl_attr_packed;

struct usb_bos_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t wTotalLength;
	uint8_t bNumDeviceCaps;
}cdecl_attr_packed;

struct usb_dev_cap_header{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDevCapabilityType;
}cdecl_attr_packed;

struct usb_ssp_cap_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDevCapabilityType;
	uint8_t bReserved;
	uint32_t bmAttributes;
	uint16_t wFunctionalitySupport;
	uint16_t wReserved;
	uint32_t bmSublinkSpeedAttr[];
}cdecl_attr_packed;

struct usb_device_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bcdUSB;
	uint8_t bDeviceClass;
	uint8_t bDeviceSubClass;
	uint8_t bDeviceProtocol;
	uint8_t bMaxPacketSize0;
	uint16_t idVendor;
	uint16_t idProduct;
	uint16_t bcdDevice;
	uint8_t iManufacturer;
	uint8_t iProduct;
	uint8_t iSerialNumber;
	uint8_t bNumConfigurations;
}cdecl_attr_packed;

struct usb_config_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t wTotalLength;
	uint8_t bNumInterfaces;
	uint8_t bConfigurationValue;
	uint8_t iConfiguration;
	uint8_t bmAttributes;
	uint8_t bMaxPower;
}cdecl_attr_packed;

struct usb_interface_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bInterfaceNumber;
	uint8_t bAlternateSetting;
	uint8_t bNumEndpoints;
	uint8_t bInterfaceClass;
	uint8_t bInterfaceSubClass;
	uint8_t bInterfaceProtocol;
	uint8_t iInterface;
}cdecl_attr_packed;

struct usb_endpoint_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bEndpointAddress;
	uint8_t bmAttributes;
	uint16_t wMaxPacketSize;
	uint8_t bInterval;
}cdecl_attr_packed;

struct usb_ss_endpoint_comp_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bMaxBurst;
	uint8_t bmAttributes;
	uint16_t wBytesPerInterval;
}cdecl_attr_packed;

static_assert(sizeof(usb_ctrlrequest)==8,"USB setup packet size mismatch");
static_assert(sizeof(usb_device_descriptor)==18,"USB device descriptor size mismatch");
static_assert(sizeof(usb_config_descriptor)==9,"USB config descriptor size mismatch");
static_assert(sizeof(usb_interface_descriptor)==9,"USB interface descriptor size mismatch");
static_assert(sizeof(usb_endpoint_descriptor)==7,"USB endpoint descriptor size mismatch");
static_assert(sizeof(usb_bos_descriptor)==5,"USB BOS descriptor size mismatch");
static_assert(sizeof(usb_dev_cap_header)==3,"USB device capability header size mismatch");
static_assert(sizeof(usb_ssp_cap_descriptor)==USB_DT_USB_SSP_CAP_BASE_SIZE,"USB SSP capability descriptor size mismatch");
static_assert(sizeof(usb_ss_endpoint_comp_descriptor)==6,"USB SuperSpeed endpoint companion descriptor size mismatch");

header_func uint16_t usb_get_le16(const void*value){
	const uint8_t*p=value;
	return (uint16_t)p[0]|((uint16_t)p[1]<<8);
}

header_func uint32_t usb_get_le32(const void*value){
	const uint8_t*p=value;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

header_func uint16_t usb_cpu_to_le16(uint16_t value){
	#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
	#else
	return __builtin_bswap16(value);
	#endif
}

header_func uint32_t usb_cpu_to_le32(uint32_t value){
	#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
	#else
	return __builtin_bswap32(value);
	#endif
}

header_func unsigned usb_ss_max_streams(const usb_ss_endpoint_comp_descriptor*comp){
	unsigned exponent;
	if(!comp||(exponent=comp->bmAttributes&0x1fU)==0||exponent>=sizeof(unsigned)*CHAR_BIT)return 0;
	return 1U<<exponent;
}

#ifdef __cplusplus
}
#endif
#endif
