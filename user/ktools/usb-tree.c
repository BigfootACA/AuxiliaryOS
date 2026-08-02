/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usb-common.h"

static const char*tree_driver(ktool_usb_device*device,unsigned interface,
	char driver[USBDEVFS_MAXDRIVERNAME+1]
){
	struct usbdevfs_getdriver request={.interface=interface};
	if(ioctl(device->fd,USBDEVFS_GETDRIVER,&request)<0)
		strlcpy(request.driver,"(none)",sizeof(request.driver));
	strlcpy(driver,request.driver,USBDEVFS_MAXDRIVERNAME+1);
	return driver;
}

static void tree_sysfs_path(ktool_usb_device*device,char*out,size_t length){
	unsigned depth=MIN(device->connection.num_ports,
		(unsigned)sizeof(device->connection.ports));
	int used;
	if(!depth){
		snprintf(out,length,"/sys/bus/usb/devices/usb%u",device->busnum);
		return;
	}
	used=snprintf(out,length,"/sys/bus/usb/devices/%u-%u",device->busnum,
		device->connection.ports[0]);
	for(unsigned i=1;i<depth&&used>=0&&(size_t)used<length;i++){
		int added=snprintf(out+used,length-(size_t)used,".%u",
			device->connection.ports[i]);
		if(added<0)break;
		used+=added;
	}
}

static void tree_details(ktool_usb_device*device,unsigned verbose,unsigned indent,
	const char*manufacturer,const char*product
){
	char sysfs[96];
	if(verbose){
		printf("%*sID %04x:%04x",(int)indent,"",
			ktool_usb_u16(&device->device->idVendor),
			ktool_usb_u16(&device->device->idProduct));
		if(manufacturer[0])printf(" %s",manufacturer);
		putchar('\n');
	}
	if(verbose>=2){
		tree_sysfs_path(device,sysfs,sizeof(sysfs));
		printf("%*s%s  %s\n",(int)indent,"",sysfs,device->path);
	}
	if(verbose>=3&&product[0])
		printf("%*sProduct=%s\n",(int)indent,"",product);
}

static void tree_row(ktool_usb_device*device,unsigned verbose,
	const struct usb_interface_descriptor*interface,const char*manufacturer,
	const char*product
){
	char driver[USBDEVFS_MAXDRIVERNAME+1];
	unsigned depth=device->connection.num_ports;
	unsigned available=MIN(depth,(unsigned)sizeof(device->connection.ports));
	unsigned number=interface?interface->bInterfaceNumber:0;
	unsigned class=interface?interface->bInterfaceClass:device->device->bDeviceClass;
	unsigned indent=depth?depth*4:0;
	tree_driver(device,number,driver);
	if(!depth)
		printf("/:  Bus %03u.Port 001: Dev %03u, Class=root_hub, Driver=%s, %uM\n",
			device->busnum,device->devnum,driver,ktool_usb_speed_mbps(device->speed));
	else printf("%*s|__ Port %03u: Dev %03u, If %u, Class=%s, Driver=%s, %uM\n",
		(int)indent,"",available?device->connection.ports[available-1]:0,
		device->devnum,number,ktool_usb_class_name(class),driver,
		ktool_usb_speed_mbps(device->speed));
	tree_details(device,verbose,indent+4,manufacturer,product);
}

void ktool_usb_print_tree(ktool_usb_device*device,unsigned verbose){
	const struct usb_descriptor_header*header;
	const struct usb_interface_descriptor*interface;
	const uint8_t*configuration;
	char manufacturer[128]={0},product[128]={0};
	size_t length,offset=0;
	bool printed=false;
	if(verbose){
		ktool_usb_string(device,device->device->iManufacturer,manufacturer,
			sizeof(manufacturer));
		ktool_usb_string(device,device->device->iProduct,product,sizeof(product));
	}
	ktool_usb_active_configuration(device,&configuration,&length);
	while(offset+sizeof(*header)<=length){
		header=(const void*)(configuration+offset);
		if(header->bLength<sizeof(*header)||header->bLength>length-offset)break;
		if(header->bDescriptorType==USB_DT_INTERFACE&&
		   header->bLength>=sizeof(*interface)){
			interface=(const void*)header;
			if(!interface->bAlternateSetting){
				tree_row(device,verbose,interface,manufacturer,product);
				printed=true;
				if(!device->connection.num_ports)break;
			}
		}
		offset+=header->bLength;
	}
	if(!printed)tree_row(device,verbose,NULL,manufacturer,product);
}
