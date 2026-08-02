/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory USB host controller self tests
 *
 */

#define TAG "usb-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<linux/usbdevice_fs.h>
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>
#include<kernel/usb.h>
static const uint8_t test_device_descriptor[]={
	18,USB_DT_DEVICE,0x00,0x02,0,0,0,64,
	0x34,0x12,0x78,0x56,0x00,0x01,1,2,3,2,
};
static const uint8_t test_second_config_descriptor[]={
	9,USB_DT_CONFIG,25,0,1,2,0,USB_CONFIG_ATT_ONE,25,
	9,USB_DT_INTERFACE,0,0,1,USB_CLASS_VENDOR_SPEC,0,0,0,
	7,USB_DT_ENDPOINT,0x84,USB_ENDPOINT_XFER_INT,8,0,4,
};
static const uint8_t test_config_descriptor[]={
	9,USB_DT_CONFIG,73,0,2,1,0,USB_CONFIG_ATT_ONE,50,
	9,USB_DT_INTERFACE,0,0,2,USB_CLASS_VENDOR_SPEC,0,0,0,
	7,USB_DT_ENDPOINT,0x01,USB_ENDPOINT_XFER_BULK,64,0,0,
	7,USB_DT_ENDPOINT,0x81,USB_ENDPOINT_XFER_BULK,64,0,0,
	9,USB_DT_INTERFACE,1,0,1,USB_CLASS_HID,
		USB_INTERFACE_SUBCLASS_BOOT,USB_INTERFACE_PROTOCOL_MOUSE,0,
	9,USB_DT_HID,0x11,0x01,0,1,USB_DT_REPORT,6,0,
	7,USB_DT_ENDPOINT,0x82,USB_ENDPOINT_XFER_INT,8,0,10,
	9,USB_DT_INTERFACE,1,1,1,USB_CLASS_HID,
		USB_INTERFACE_SUBCLASS_BOOT,USB_INTERFACE_PROTOCOL_MOUSE,0,
	7,USB_DT_ENDPOINT,0x83,USB_ENDPOINT_XFER_INT,8,0,4,
};
static const uint8_t test_report_descriptor[]={
	0x05,0x01,0x09,0x02,0xa1,0x01,
};
typedef struct usb_test_state{
	usb_hcd hcd;
	uint8_t bulk_data[64];
	size_t bulk_length;
	uint8_t address;
	uint8_t configuration;
	uint8_t alternate;
	bool fail_next;
	unsigned starts;
	unsigned stops;
	unsigned resets;
	unsigned controls;
	unsigned clear_halts;
	unsigned bulks;
	unsigned interrupts;
}usb_test_state;
static size_t passed,failed;
static unsigned probes[2],disconnects[2];
static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}
static int test_start(usb_hcd*hcd){
	((usb_test_state*)hcd->data)->starts++;
	return 0;
}

static void test_stop(usb_hcd*hcd){
	((usb_test_state*)hcd->data)->stops++;
}

static int test_reset(usb_hcd*hcd,usb_device*udev){
	usb_test_state*state=hcd->data;
	state->resets++;
	if(!udev->registered)
		state->address=0,state->configuration=0,state->alternate=0;
	return 0;
}

static int copy_control_data(usb_urb*urb,const void*data,size_t len){
	size_t count=MIN(len,urb->transfer_buffer_length);
	if(count)memcpy(urb->transfer_buffer,data,count);
	urb->actual_length=count;
	return 0;
}

static int test_control(usb_test_state*state,usb_urb*urb){
	usb_ctrlrequest*setup=&urb->setup_packet;
	uint16_t value=usb_get_le16(&setup->wValue);
	state->controls++;
	if(setup->bRequest==USB_REQ_GET_DESCRIPTOR){
		switch(value>>8){
			case USB_DT_DEVICE:return copy_control_data(urb,test_device_descriptor,
				sizeof(test_device_descriptor));
			case USB_DT_CONFIG:
				if((value&0xff)==0)return copy_control_data(urb,
					test_config_descriptor,sizeof(test_config_descriptor));
				if((value&0xff)==1)return copy_control_data(urb,
					test_second_config_descriptor,
					sizeof(test_second_config_descriptor));
				return EPIPE;
			case USB_DT_REPORT:return copy_control_data(urb,test_report_descriptor,
				sizeof(test_report_descriptor));
			default:return EPIPE;
		}
	}
	if(setup->bRequest==USB_REQ_SET_ADDRESS){
		if(urb->dev->address)return EPROTO;
		state->address=(uint8_t)value;
		return 0;
	}
	if(setup->bRequest==USB_REQ_SET_CONFIGURATION){
		if(urb->dev->address!=state->address)return EPROTO;
		state->configuration=(uint8_t)value,state->alternate=0;
		return 0;
	}
	if(setup->bRequest==USB_REQ_CLEAR_FEATURE&&
	   (setup->bRequestType&USB_RECIP_MASK)==USB_RECIP_ENDPOINT&&
	   value==USB_ENDPOINT_HALT){
		state->clear_halts++;
		return 0;
	}
	if(setup->bRequest==USB_REQ_SET_INTERFACE){
		if(usb_get_le16(&setup->wIndex)!=1||value>1)return EINVAL;
		state->alternate=(uint8_t)value;
		return 0;
	}
	return EPIPE;
}

static int test_submit(usb_hcd*hcd,usb_urb*urb){
	usb_test_state*state=hcd->data;
	size_t count;
	if(state->fail_next){state->fail_next=false;return EIO;}
	if(urb->type==USB_TRANSFER_CONTROL)return test_control(state,urb);
	if(!state->configuration)return ENODEV;
	if(urb->type==USB_TRANSFER_BULK){
		state->bulks++;
		if(urb->endpoint_address==0x01){
			if(urb->transfer_buffer_length>sizeof(state->bulk_data))return EMSGSIZE;
			memcpy(state->bulk_data,urb->transfer_buffer,urb->transfer_buffer_length);
			state->bulk_length=urb->actual_length=urb->transfer_buffer_length;
			return 0;
		}
		if(urb->endpoint_address==0x81){
			count=MIN(state->bulk_length,urb->transfer_buffer_length);
			memcpy(urb->transfer_buffer,state->bulk_data,count);
			urb->actual_length=count;
			return 0;
		}
		return EPIPE;
	}
	if(urb->type==USB_TRANSFER_INTERRUPT){
		static const uint8_t report[]={1,2,3};
		state->interrupts++;
		if((state->alternate==0&&urb->endpoint_address!=0x82)||
			(state->alternate==1&&urb->endpoint_address!=0x83))return EPIPE;
		return copy_control_data(urb,report,sizeof(report));
	}
	return ENOTSUP;
}

static const usb_hcd_ops test_hcd_ops={
	.start=test_start,.stop=test_stop,.submit_urb=test_submit,
	.reset_device=test_reset,
};

static int test_probe(usb_interface*interface,const usb_device_id*id){
	unsigned number=interface->number;
	(void)id;
	if(number>1)return EINVAL;
	probes[number]++;
	usb_set_intfdata(interface,&probes[number]);
	return 0;
}

static void test_disconnect(usb_interface*interface){
	if(interface->number<2)disconnects[interface->number]++;
	usb_set_intfdata(interface,NULL);
}

static const usb_device_id vendor_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_VENDOR_SPEC,0,0)},
	{},
};
static const usb_device_id hid_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_HID,USB_INTERFACE_SUBCLASS_BOOT,
		USB_INTERFACE_PROTOCOL_MOUSE)},
	{},
};
static usb_driver vendor_driver={
	.name="usb-test-vendor",.id_table=vendor_ids,
	.probe=test_probe,.disconnect=test_disconnect,
};
static usb_driver hid_driver={
	.name="usb-test-hid",.id_table=hid_ids,
	.probe=test_probe,.disconnect=test_disconnect,
};

static void completed(usb_urb*urb){
	bool*called=urb->context;
	*called=true;
}

static file*test_usbfs_abi(usb_test_state*state,usb_device*udev){
	const uintn_t base=0x12000000;
	struct usbdevfs_connectinfo connect;
	struct usbdevfs_conninfo_ex connex;
	struct usbdevfs_getdriver getdriver={.interface=0};
	struct usbdevfs_disconnect_claim disconnect_claim;
	struct usbdevfs_ioctl driver_ioctl={.ifno=0,.ioctl_code=USBDEVFS_CONNECT};
	struct usbdevfs_ctrltransfer control;
	struct usbdevfs_bulktransfer bulk;
	mm_struct*mm=NULL;
	file*fo=NULL;
	char path[64];
	uint8_t descriptors[sizeof(test_device_descriptor)+sizeof(test_config_descriptor)+
		sizeof(test_second_config_descriptor)];
	uint8_t data[8]={0},tx[]={0x91,0x82,0x73,0x64};
	uint32_t capabilities=0;
	unsigned number=0;
	int configuration;
	size_t done=0;
	intn_t result=-1;
	int r;
	if(snprintf(path,sizeof(path),"/dev/bus/usb/%03d/%03u",
	   udev->bus->busnum,udev->address)<=0)return NULL;
	r=file_open(NULL,&fo,path,FILE_RW);
	check(r==0&&fo&&fo->type==FILE_CHAR&&major(fo->rdev)==189&&
		minor(fo->rdev)==(unsigned)(udev->bus->busnum-1)*128+udev->address-1,
		"publish a Linux usbfs device node");
	if(r||!fo)return NULL;
	memzero(descriptors,sizeof(descriptors));
	r=file_read(fo,descriptors,sizeof(descriptors),&done);
	check(r==0&&done==sizeof(descriptors)&&
		!memcmp(descriptors,test_device_descriptor,sizeof(test_device_descriptor))&&
		!memcmp(descriptors+sizeof(test_device_descriptor),test_config_descriptor,
			sizeof(test_config_descriptor))&&
		!memcmp(descriptors+sizeof(test_device_descriptor)+
			sizeof(test_config_descriptor),test_second_config_descriptor,
			sizeof(test_second_config_descriptor)),
		"read every configuration in the Linux usbfs descriptor stream");
	check(file_set_pos(fo,sizeof(test_device_descriptor))==0&&
		file_read(fo,data,sizeof(data),&done)==0&&done==sizeof(data)&&
		!memcmp(data,test_config_descriptor,sizeof(data)),
		"seek within the usbfs descriptor stream");
	if(unlikely(!(mm=mm_new())||mm_map_area(mm,base,2*PAGE_SIZE,
	   VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0)){
		check(false,"allocate a usbfs ioctl address space");
		if(mm)mm_unref(mm);
		return fo;
	}
	check(file_ioctl(fo,USBDEVFS_GET_SPEED,0,mm,&result)==0&&
		result==USB_SPEED_FULL,"return Linux USB speed enum values");
	result=-1;
	check(file_ioctl(fo,USBDEVFS_CONNECTINFO,base,mm,&result)==0&&
		mm_copy_from_user(mm,&connect,base,sizeof(connect))==0&&
		connect.devnum==udev->address&&!connect.slow,
		"return the legacy usbfs connection information");
	check(file_ioctl(fo,USBDEVFS_CONNINFO_EX(sizeof(connex)),base,mm,&result)==0&&
		mm_copy_from_user(mm,&connex,base,sizeof(connex))==0&&
		connex.size==sizeof(connex)&&connex.busnum==(unsigned)udev->bus->busnum&&
		connex.devnum==udev->address&&connex.speed==USB_SPEED_FULL&&
		connex.num_ports==1&&connex.ports[0]==1,
		"return variable-length usbfs connection information");
	check(file_ioctl(fo,USBDEVFS_GET_CAPABILITIES,base,mm,&result)==0&&
		mm_copy_from_user(mm,&capabilities,base,sizeof(capabilities))==0&&
		capabilities==USBDEVFS_CAP_CONNINFO_EX,
		"advertise only implemented usbfs capabilities");
	check(mm_write_user(mm,base,&getdriver,sizeof(getdriver))==0&&
		file_ioctl(fo,USBDEVFS_GETDRIVER,base,mm,&result)==0&&
		mm_copy_from_user(mm,&getdriver,base,sizeof(getdriver))==0&&
		!strcmp(getdriver.driver,vendor_driver.name),
		"report the bound interface driver through usbfs");
	getdriver.interface=99;
	check(mm_write_user(mm,base,&getdriver,sizeof(getdriver))==0&&
		file_ioctl(fo,USBDEVFS_GETDRIVER,base,mm,&result)==ENODATA,
		"return Linux ENODATA for an absent usbfs interface driver");
	check(mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_CLAIMINTERFACE,base,mm,&result)==EBUSY,
		"refuse a usbfs claim while a kernel driver owns the interface");
	disconnect_claim=(struct usbdevfs_disconnect_claim){.interface=0,
		.flags=USBDEVFS_DISCONNECT_CLAIM_IF_DRIVER};
	strlcpy(disconnect_claim.driver,"another-driver",sizeof(disconnect_claim.driver));
	check(mm_write_user(mm,base,&disconnect_claim,sizeof(disconnect_claim))==0&&
		file_ioctl(fo,USBDEVFS_DISCONNECT_CLAIM,base,mm,&result)==EBUSY&&
		udev->interfaces[0].driver==&vendor_driver&&!disconnects[0],
		"honor the usbfs disconnect-claim driver match condition");
	disconnect_claim.flags=USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER;
	strlcpy(disconnect_claim.driver,vendor_driver.name,sizeof(disconnect_claim.driver));
	check(mm_write_user(mm,base,&disconnect_claim,sizeof(disconnect_claim))==0&&
		file_ioctl(fo,USBDEVFS_DISCONNECT_CLAIM,base,mm,&result)==EBUSY&&
		udev->interfaces[0].driver==&vendor_driver&&!disconnects[0],
		"honor the usbfs disconnect-claim driver exclusion");
	disconnect_claim.flags=USBDEVFS_DISCONNECT_CLAIM_IF_DRIVER;
	check(mm_write_user(mm,base,&disconnect_claim,sizeof(disconnect_claim))==0&&
		file_ioctl(fo,USBDEVFS_DISCONNECT_CLAIM,base,mm,&result)==0&&
		udev->interfaces[0].driver==NULL&&
		udev->interfaces[0].claim_owner&&disconnects[0]==1,
		"atomically disconnect and claim a kernel-owned interface");
	check(mm_write_user(mm,base,&driver_ioctl,sizeof(driver_ioctl))==0&&
		file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==EBUSY,
		"refuse to reconnect a usbfs-claimed interface");
	check(mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_RELEASEINTERFACE,base,mm,&result)==0&&
		udev->interfaces[0].driver==NULL,
		"release a disconnected usbfs interface without an implicit rebind");
	result=-1;
	check(mm_write_user(mm,base,&driver_ioctl,sizeof(driver_ioctl))==0&&
		file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==0&&result==1&&
		udev->interfaces[0].driver==&vendor_driver&&probes[0]==2,
		"reconnect a detached interface through the Linux usbfs ioctl wrapper");
	driver_ioctl.ioctl_code=USBDEVFS_DISCONNECT;
	check(mm_write_user(mm,base,&driver_ioctl,sizeof(driver_ioctl))==0&&
		file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==0&&
		udev->interfaces[0].driver==NULL&&disconnects[0]==2,
		"disconnect a driver through the Linux usbfs ioctl wrapper");
	check(file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==ENODATA,
		"return Linux ENODATA when no interface driver is connected");
	control=(struct usbdevfs_ctrltransfer){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,.wValue=(uint16_t)USB_DT_DEVICE<<8,
		.wLength=sizeof(test_device_descriptor),.timeout=1000,
		.data=(void*)(uintptr_t)(base+512),
	};
	check(mm_write_user(mm,base,&control,sizeof(control))==0&&
		file_ioctl(fo,USBDEVFS_CONTROL,base,mm,&result)==0&&
		result==sizeof(test_device_descriptor)&&
		mm_copy_from_user(mm,data,base+512,sizeof(data))==0&&
		!memcmp(data,test_device_descriptor,sizeof(data)),
		"execute a nested-pointer USBDEVFS_CONTROL transfer");
	check(mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_CLAIMINTERFACE,base,mm,&result)==0,
		"claim an unbound interface through usbfs");
	bulk=(struct usbdevfs_bulktransfer){.ep=0x01,.len=sizeof(tx),.timeout=1000,
		.data=(void*)(uintptr_t)(base+512)};
	check(mm_write_user(mm,base+512,tx,sizeof(tx))==0&&
		mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==0&&result==sizeof(tx),
		"send a nested-pointer USBDEVFS_BULK transfer");
	bulk.ep=0x81,bulk.len=sizeof(data),bulk.data=(void*)(uintptr_t)(base+768);
	memzero(data,sizeof(data));
	check(mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==0&&result==sizeof(tx)&&
		mm_copy_from_user(mm,data,base+768,sizeof(tx))==0&&
		!memcmp(data,tx,sizeof(tx)),
		"receive a short USBDEVFS_BULK transfer");
	bulk.ep=0x01,bulk.len=(unsigned)(INT_MAX-sizeof(usb_urb));
	bulk.data=(void*)(uintptr_t)(base+512);
	check(mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==EINVAL,
		"reject the Linux usbfs bulk length overflow boundary");
	number=0x01;
	check(mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_RESETEP,base,mm,&result)==0,
		"reset a claimed usbfs endpoint");
	check(file_ioctl(fo,USBDEVFS_CLEAR_HALT,base,mm,&result)==0&&
		state->clear_halts==1,"clear a claimed usbfs endpoint halt");
	configuration=0;
	check(mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==EBUSY,
		"refuse configuration changes while usbfs owns an interface");
	number=0;
	check(mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_RELEASEINTERFACE,base,mm,&result)==0,
		"release a usbfs interface claim");
	check(usb_unregister_driver(&vendor_driver)==0,
		"unregister a detached interface driver before configuration changes");
	check(mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==EBUSY,
		"refuse configuration changes while a kernel driver owns an interface");
	check(usb_unregister_driver(&hid_driver)==0&&
		udev->interfaces[1].driver==NULL&&disconnects[1]==1,
		"unbind kernel interfaces before a usbfs configuration change");
	configuration=udev->config.bConfigurationValue;
	check(usb_set_interface(&udev->interfaces[1],1)==0&&state->alternate==1&&
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0&&
		state->alternate==0&&
		udev->interfaces[1].cur_altsetting->desc.bAlternateSetting==0,
		"reset alternate settings when reselecting the current configuration");
	configuration=2;
	check(mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0&&
		udev->configuration_value==2&&udev->config.bConfigurationValue==2&&
		udev->num_interfaces==1&&usb_find_endpoint(udev,0x84)&&
		!usb_find_endpoint(udev,0x82),
		"select and publish a non-default USB configuration");
	configuration=1;
	check(mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0&&
		udev->configuration_value==1&&udev->config.bConfigurationValue==1&&
		udev->num_interfaces==2&&usb_find_endpoint(udev,0x82)&&
		!usb_find_endpoint(udev,0x84),
		"restore the default USB configuration");
	configuration=-1;
	r=mm_write_user(mm,base,&configuration,sizeof(configuration));
	if(!r)r=file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result);
	bulk.len=sizeof(tx);
	check(r==0&&mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==ESRCH,
		"accept -1 and return ESRCH for bulk on an unconfigured device");
	configuration=udev->config.bConfigurationValue;
	check(mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0,
		"restore usbfs device configuration after the error check");
	check(usb_register_driver(&vendor_driver)==0&&
		udev->interfaces[0].driver==&vendor_driver&&probes[0]==3,
		"bind a detached interface after restoring the USB configuration");
	check(usb_register_driver(&hid_driver)==0&&
		udev->interfaces[1].driver==&hid_driver&&probes[1]==2,
		"rebind interfaces after restoring the USB configuration");
	check(file_ioctl(fo,USBDEVFS_RESET,0,mm,&result)==0&&state->resets==2,
		"reset a device through USBDEVFS_RESET");
	check(file_ioctl(fo,USBDEVFS_CONNINFO_EX(3),base,mm,&result)==EINVAL&&
		file_ioctl(fo,0,base,mm,&result)==ENOTTY,
		"reject malformed and unknown usbfs ioctl commands");
	mm_unref(mm);
	return fo;
}

int usb_selftest(void){
	usb_test_state state;
	usb_device*udev=NULL;
	usb_interface*vendor,*hid;
	usb_endpoint*endpoint;
	usb_urb*urb;
	file*usbfo=NULL;
	char usbpath[64]={0};
	uint8_t tx[]={0x10,0x20,0x30,0x40},rx[8],malformed[sizeof(test_config_descriptor)];
	size_t actual,length;
	bool callback=false;
	intn_t ioctl_result=0;
	int r;
	passed=failed=0;
	memzero(&state,sizeof(state));
	memzero(probes,sizeof(probes)),memzero(disconnects,sizeof(disconnects));
	strlcpy(state.hcd.bus.name,"usb-selftest",sizeof(state.hcd.bus.name));
	state.hcd.bus.busnum=-1,state.hcd.ops=&test_hcd_ops,state.hcd.data=&state;
	log_info("=== USB self test start ===");
	check(usb_register_hcd(&state.hcd)==0&&state.starts==1,
		"register and start a USB host controller");
	if(!state.hcd.bus.registered)goto done;
	check(usb_register_driver(&vendor_driver)==0,
		"register an interface driver before enumeration");
	r=usb_enumerate_device(&state.hcd,NULL,1,USB_SPEED_FULL,&udev);
	check(r==0&&udev&&udev->registered&&state.address==udev->address&&
		state.configuration==1,"enumerate and configure a USB device");
	if(!udev)goto cleanup;
	check(usb_find_device(&state.hcd.bus,udev->address)==udev&&
		usb_get_le16(&udev->descriptor.idVendor)==0x1234&&
		usb_get_le16(&udev->descriptor.idProduct)==0x5678,
		"publish parsed device identity and address");
	vendor=usb_find_interface(udev,0),hid=usb_find_interface(udev,1);
	check(udev->num_interfaces==2&&vendor&&vendor->num_altsettings==1&&
		hid&&hid->num_altsettings==2,"parse interfaces and alternate settings");
	check(vendor&&vendor->driver==&vendor_driver&&probes[0]==1,
		"bind a driver registered before its interface");
	check(hid&&hid->driver==NULL,"leave an unmatched HID interface unbound");
	check(usb_register_driver(&hid_driver)==0&&hid&&
		hid->driver==&hid_driver&&probes[1]==1,
		"bind a driver registered after its interface");
	snprintf(usbpath,sizeof(usbpath),"/dev/bus/usb/%03d/%03u",
		udev->bus->busnum,udev->address);
	usbfo=test_usbfs_abi(&state,udev);
	vendor=usb_find_interface(udev,0),hid=usb_find_interface(udev,1);
	check(hid&&usb_find_extra_descriptor(hid->cur_altsetting,USB_DT_HID,0,
		&length)&&length==9,"expose HID class descriptors to interface drivers");
	endpoint=usb_find_endpoint(udev,0x82);
	check(endpoint&&usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT&&
		usb_endpoint_dir_in(endpoint)&&endpoint->max_packet_size==8,
		"parse endpoint direction, type and packet size");
	check(usb_bulk_msg(udev,0x01,tx,sizeof(tx),&actual)==0&&actual==sizeof(tx),
		"send a bulk OUT transfer");
	memzero(rx,sizeof(rx));
	check(usb_bulk_msg(udev,0x81,rx,sizeof(rx),&actual)==0&&actual==sizeof(tx)&&
		memcmp(rx,tx,sizeof(tx))==0,"receive a short bulk IN transfer");
	memzero(rx,sizeof(rx));
	check(usb_control_msg(udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,
		USB_REQ_GET_DESCRIPTOR,(uint16_t)USB_DT_REPORT<<8,1,rx,sizeof(rx),
		&actual)==0&&actual==sizeof(test_report_descriptor)&&
		memcmp(rx,test_report_descriptor,actual)==0,
		"fetch a HID report descriptor with a control transfer");
	memzero(rx,sizeof(rx));
	check(usb_interrupt_msg(udev,0x82,rx,sizeof(rx),0,&actual)==0&&actual==3&&
		rx[0]==1&&rx[1]==2&&rx[2]==3,"receive an interrupt IN report");
	check(hid&&usb_set_interface(hid,1)==0&&state.alternate==1&&
		usb_find_endpoint(udev,0x83)&&!usb_find_endpoint(udev,0x82),
		"select and publish an alternate interface setting");
	check(usb_set_interface(hid,0)==0&&state.alternate==0,
		"restore the default interface setting");
	urb=usb_alloc_urb();
	if(urb){
		usb_fill_bulk_urb(urb,udev,0x81,rx,sizeof(rx),completed,&callback);
		r=usb_submit_urb(urb);
		check(r==0&&urb->status==0&&urb->actual_length==sizeof(tx)&&callback,
			"submit and complete an allocated URB");
		usb_free_urb(urb);
	}else check(false,"allocate a USB request block");
	check(usb_bulk_msg(udev,0x82,rx,sizeof(rx),NULL)==EINVAL,
		"reject a transfer helper used with the wrong endpoint type");
	check(usb_interrupt_msg(udev,0x84,rx,sizeof(rx),1,NULL)==ENOENT,
		"reject a transfer to an absent endpoint");
	memcpy(malformed,test_config_descriptor,sizeof(malformed));
	malformed[18]=1;
	check(usb_parse_configuration(&(usb_device){0},malformed,sizeof(malformed))==EINVAL,
		"reject a malformed endpoint descriptor chain");
	state.fail_next=true;
	check(usb_bulk_msg(udev,0x81,rx,sizeof(rx),NULL)==EIO&&
		!mutex_is_locked(&state.hcd.io_lock),
		"release the host lock after an injected transfer error");
	check(usb_unregister_driver(&hid_driver)==0&&hid->driver==NULL&&
		disconnects[1]==2,"disconnect interfaces when a driver is removed");
	check(usb_register_driver(&hid_driver)==0&&hid->driver==&hid_driver&&
		probes[1]==3,"rebind an interface after driver re-registration");
	cleanup:r=usb_unregister_hcd(&state.hcd),udev=NULL;
	check(r==0&&!state.hcd.bus.registered&&state.stops==1&&
		disconnects[0]==3&&disconnects[1]==3,
		"disconnect devices and stop the host controller");
	if(usbfo){
		memzero(rx,sizeof(rx)),actual=1;
		check(file_read(usbfo,rx,sizeof(rx),&actual)==ENODEV&&!actual&&
			file_ioctl(usbfo,USBDEVFS_GET_SPEED,0,NULL,&ioctl_result)==ENODEV,
			"keep an unplugged usbfs fd valid until close");
		file_unref(usbfo),usbfo=NULL;
		check(file_open(NULL,&usbfo,usbpath,FILE_READ)==ENOENT,
			"remove the usbfs node when the device disconnects");
		if(usbfo)file_unref(usbfo),usbfo=NULL;
	}
	if(vendor_driver.registered)check(usb_unregister_driver(&vendor_driver)==0,
		"unregister the vendor interface driver");
	if(hid_driver.registered)check(usb_unregister_driver(&hid_driver)==0,
		"unregister the HID interface driver");
	done:if(state.hcd.bus.registered)usb_unregister_hcd(&state.hcd);
	if(usbfo)file_unref(usbfo);
	if(vendor_driver.registered)usb_unregister_driver(&vendor_driver);
	if(hid_driver.registered)usb_unregister_driver(&hid_driver);
	log_info("=== USB self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed);
	return failed?EIO:0;
}
