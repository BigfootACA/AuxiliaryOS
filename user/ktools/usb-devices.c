/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usb-common.h"

static const char*short_class(unsigned value){
	switch(value){
		case USB_CLASS_PER_INTERFACE:return ">ifc ";
		case USB_CLASS_AUDIO:return "audio";
		case USB_CLASS_COMM:return "comm ";
		case USB_CLASS_HID:return "HID  ";
		case USB_CLASS_PRINTER:return "print";
		case USB_CLASS_MASS_STORAGE:return "stor.";
		case USB_CLASS_HUB:return "hub  ";
		case USB_CLASS_VIDEO:return "video";
		case USB_CLASS_VENDOR_SPEC:return "vend.";
		default:return "unk. ";
	}
}

static const char*short_transfer(unsigned value){
	switch(value&USB_ENDPOINT_XFERTYPE_MASK){
		case USB_ENDPOINT_XFER_CONTROL:return "Ctrl";
		case USB_ENDPOINT_XFER_ISOC:return "Isoc";
		case USB_ENDPOINT_XFER_BULK:return "Bulk";
		case USB_ENDPOINT_XFER_INT:return "Int.";
		default:return "Unkn";
	}
}

static void print_strings(ktool_usb_device*device){
	char text[128];
	if(ktool_usb_string(device,device->device->iManufacturer,text,sizeof(text))==0)
		printf("S:  Manufacturer=%s\n",text);
	if(ktool_usb_string(device,device->device->iProduct,text,sizeof(text))==0)
		printf("S:  Product=%s\n",text);
	if(ktool_usb_string(device,device->device->iSerialNumber,text,sizeof(text))==0)
		printf("S:  SerialNumber=%s\n",text);
}

static int usb_devices_visit(ktool_usb_device*device,void*data){
	const struct usb_descriptor_header*header;
	const struct usb_interface_descriptor*interface;
	const struct usb_endpoint_descriptor*endpoint;
	const struct usb_config_descriptor*config;
	struct usbdevfs_getdriver driver;
	unsigned depth=device->connection.num_ports;
	unsigned parent=0,port=depth?device->connection.ports[MIN(depth,7U)-1]:0;
	size_t offset=0;
	(void)data;
	printf("T:  Bus=%02u Lev=%02u Prnt=%02u Port=%02u Cnt=%02u Dev#=%3u Spd=%u MxCh= 0\n",
		device->busnum,depth,parent,port,port,device->devnum,
		ktool_usb_speed_mbps(device->speed));
	printf("D:  Ver=%2x.%02x Cls=%02x(%s) Sub=%02x Prot=%02x MxPS=%u #Cfgs=%3u\n",
		ktool_usb_u16(&device->device->bcdUSB)>>8,
		ktool_usb_u16(&device->device->bcdUSB)&0xff,
		device->device->bDeviceClass,short_class(device->device->bDeviceClass),
		device->device->bDeviceSubClass,device->device->bDeviceProtocol,
		device->device->bMaxPacketSize0,device->device->bNumConfigurations);
	printf("P:  Vendor=%04x ProdID=%04x Rev=%02x.%02x\n",
		ktool_usb_u16(&device->device->idVendor),
		ktool_usb_u16(&device->device->idProduct),
		ktool_usb_u16(&device->device->bcdDevice)>>8,
		ktool_usb_u16(&device->device->bcdDevice)&0xff);
	print_strings(device);
	while(offset+sizeof(*header)<=device->configuration_length){
		header=(const struct usb_descriptor_header*)(device->configuration+offset);
		if(header->bLength<sizeof(*header)||
		   header->bLength>device->configuration_length-offset)break;
		if(header->bDescriptorType==USB_DT_CONFIG&&
		   header->bLength>=sizeof(*config)){
			config=(const struct usb_config_descriptor*)header;
			printf("C:  #Ifs=%2u Cfg#=%2u Atr=%02x MxPwr=%umA\n",
				config->bNumInterfaces,config->bConfigurationValue,
				config->bmAttributes,config->bMaxPower*2);
		}else if(header->bDescriptorType==USB_DT_INTERFACE&&
		   header->bLength>=sizeof(*interface)){
			interface=(const struct usb_interface_descriptor*)header;
			driver=(struct usbdevfs_getdriver){.interface=interface->bInterfaceNumber};
			if(ioctl(device->fd,USBDEVFS_GETDRIVER,&driver)<0)
				strlcpy(driver.driver,"(none)",sizeof(driver.driver));
			printf("I:  If#=%2u Alt=%2u #EPs=%2u Cls=%02x(%s) Sub=%02x Prot=%02x Driver=%s\n",
				interface->bInterfaceNumber,interface->bAlternateSetting,
				interface->bNumEndpoints,interface->bInterfaceClass,
				short_class(interface->bInterfaceClass),interface->bInterfaceSubClass,
				interface->bInterfaceProtocol,driver.driver);
		}else if(header->bDescriptorType==USB_DT_ENDPOINT&&
		   header->bLength>=sizeof(*endpoint)){
			endpoint=(const struct usb_endpoint_descriptor*)header;
			printf("E:  Ad=%02x(%c) Atr=%02x(%s) MxPS=%4u Ivl=%ums\n",
				endpoint->bEndpointAddress,
				(endpoint->bEndpointAddress&USB_DIR_IN)?'I':'O',
				endpoint->bmAttributes,short_transfer(endpoint->bmAttributes),
				ktool_usb_u16(&endpoint->wMaxPacketSize),endpoint->bInterval);
		}
		offset+=header->bLength;
	}
	putchar('\n');
	return 0;
}

int usb_devices_main(int argc,char**argv){
	if(argc>1){
		if(argc==2&&(!strcmp(argv[1],"-h")||!strcmp(argv[1],"--help"))){
			puts("Usage: usb-devices\nDisplay details of USB devices.");
			return 0;
		}
		ktool_error("no arguments are supported");
		return 1;
	}
	if(ktool_usb_scan(usb_devices_visit,NULL)<0){
		ktool_perror("/dev/bus/usb");
		return 1;
	}
	return 0;
}
