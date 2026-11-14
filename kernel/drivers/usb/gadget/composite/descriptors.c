/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/board-serial.h>
#include<kernel/core/sections.h>
#include<kernel/usb/usb.h>
#include"composite.h"

typedef struct usb_composite_qualifier{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bcdUSB;
	uint8_t bDeviceClass;
	uint8_t bDeviceSubClass;
	uint8_t bDeviceProtocol;
	uint8_t bMaxPacketSize0;
	uint8_t bNumConfigurations;
	uint8_t bReserved;
}cdecl_attr_packed usb_composite_qualifier;

typedef struct usb_composite_extension_capability{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDevCapabilityType;
	uint32_t bmAttributes;
}cdecl_attr_packed usb_composite_extension_capability;

typedef struct usb_composite_superspeed_capability{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDevCapabilityType;
	uint8_t bmAttributes;
	uint16_t wSpeedsSupported;
	uint8_t bFunctionalitySupport;
	uint8_t bU1DevExitLat;
	uint16_t bU2DevExitLat;
}cdecl_attr_packed usb_composite_superspeed_capability;

typedef struct usb_composite_platform_capability{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDevCapabilityType;
	uint8_t bReserved;
	uint8_t UUID[16];
	uint32_t dwWindowsVersion;
	uint16_t wMSOSDescriptorSetTotalLength;
	uint8_t bMS_VendorCode;
	uint8_t bAltEnumCode;
}cdecl_attr_packed usb_composite_platform_capability;

typedef struct usb_composite_bos{
	usb_bos_descriptor bos;
	usb_composite_extension_capability extension;
	usb_composite_superspeed_capability superspeed;
	usb_composite_platform_capability platform;
}cdecl_attr_packed usb_composite_bos;

static_assert(sizeof(usb_composite_qualifier)==10,"USB device qualifier descriptor size mismatch");
static_assert(sizeof(usb_composite_extension_capability)==7,"USB extension capability descriptor size mismatch");
static_assert(sizeof(usb_composite_superspeed_capability)==10,"USB SuperSpeed capability descriptor size mismatch");
static_assert(sizeof(usb_composite_platform_capability)==28,
	"USB platform capability descriptor size mismatch");
static_assert(offsetof(usb_composite_bos,platform)==22,
	"USB platform capability descriptor offset mismatch");

static int composite_copy(const void*source,size_t source_length,void*buffer,size_t capacity,size_t*length){
	if(unlikely(!source||!buffer||!length))return EINVAL;
	if(source_length>capacity)return ENOSPC;
	memcpy(buffer,source,source_length);
	*length=source_length;
	return 0;
}

static uint16_t composite_bcdusb(usb_composite_state*state,bool superspeed){
	if(superspeed)return 0x0310;
	if(state->gadget->max_speed>=USB_SPEED_SUPER||
		usb_composite_os_descriptor_present(state))return 0x0210;
	return 0x0200;
}

static bool composite_use_iad_class(const usb_composite_state*state){
	bool iad=false;
	for(unsigned i=0;i<state->function_count;i++){
		if(state->functions[i].driver->require_per_interface_class)return false;
		if(state->functions[i].driver->has_iad)iad=true;
	}
	return iad;
}

static bool composite_device_identity(usb_composite_state*state,uint16_t*vendor,uint16_t*product){
	usb_function*function=&state->functions[0];
	*vendor=0x1d6b;*product=0x1040;
	return state->function_count==1&&function->driver->device_identity&&
		function->driver->device_identity(function,vendor,product);
}

static int composite_device(usb_composite_state*state,void*buffer,size_t capacity,size_t*length){
	bool superspeed=state->gadget->speed>=USB_SPEED_SUPER;
	uint16_t vendor,product;
	bool function_identity=composite_device_identity(state,&vendor,&product);
	bool iad=!function_identity&&composite_use_iad_class(state);
	const usb_device_descriptor descriptor={
		.bLength=sizeof(descriptor),
		.bDescriptorType=USB_DT_DEVICE,
		.bcdUSB=usb_cpu_to_le16(composite_bcdusb(state,superspeed)),
		.bDeviceClass=iad?USB_CLASS_MISC:USB_CLASS_PER_INTERFACE,
		.bDeviceSubClass=iad?0x02:0,
		.bDeviceProtocol=iad?0x01:0,
		.bMaxPacketSize0=superspeed?9U:(uint8_t)state->gadget->ep0->maxpacket,
		.idVendor=usb_cpu_to_le16(vendor),
		.idProduct=usb_cpu_to_le16(product),
		.bcdDevice=usb_cpu_to_le16(0x0100),
		.iManufacturer=1,
		.iProduct=2,
		.iSerialNumber=3,
		.bNumConfigurations=1,
	};
	return composite_copy(&descriptor,sizeof(descriptor),buffer,capacity,length);
}

static int composite_qualifier(usb_composite_state*state,void*buffer,size_t capacity,size_t*length){
	uint16_t vendor,product;
	bool function_identity=composite_device_identity(state,&vendor,&product);
	bool iad=!function_identity&&composite_use_iad_class(state);
	const usb_composite_qualifier descriptor={
		.bLength=sizeof(descriptor),
		.bDescriptorType=USB_DT_DEVICE_QUALIFIER,
		.bcdUSB=usb_cpu_to_le16(composite_bcdusb(state,false)),
		.bDeviceClass=iad?USB_CLASS_MISC:USB_CLASS_PER_INTERFACE,
		.bDeviceSubClass=iad?0x02:0,
		.bDeviceProtocol=iad?0x01:0,
		.bMaxPacketSize0=(uint8_t)state->gadget->ep0->maxpacket,
		.bNumConfigurations=1,
		.bReserved=0,
	};
	return composite_copy(&descriptor,sizeof(descriptor),buffer,capacity,length);
}

static int composite_bos_descriptor(usb_composite_state*state,void*buffer,size_t capacity,size_t*length){
	struct usb_dcd_config_params params = {
		.besl_baseline = USB_DEFAULT_BESL_UNSPECIFIED,
		.besl_deep = USB_DEFAULT_BESL_UNSPECIFIED,
		.bU1devExitLat = 1,
		.bU2DevExitLat = 500,
	};
	uint32_t extension_attributes = 0x06;

	if (state->gadget->ops && state->gadget->ops->get_config_params)
		state->gadget->ops->get_config_params(state->gadget, &params);
	if (params.besl_baseline <= 15U)
		extension_attributes |= BIT(3) | (params.besl_baseline << 8);
	if (params.besl_deep <= 15U)
		extension_attributes |= BIT(4) | (params.besl_deep << 12);
	static const uint8_t uuid[]={
		0xdf,0x60,0xdd,0xd8,0x89,0x45,0xc7,0x4c,
		0x9c,0xd2,0x65,0x9d,0x9e,0x64,0x8a,0x9f,
	};
	/* A SuperSpeed device always reports the USB 2.0 extension; without LPM its attributes are 0. */
	const bool extension_present=state->gadget->lpm_capable||state->gadget->max_speed>=USB_SPEED_SUPER;
	const usb_composite_extension_capability extension={
		.bLength=sizeof(extension),
		.bDescriptorType=USB_DT_DEVICE_CAPABILITY,
		.bDevCapabilityType=2,
		.bmAttributes = usb_cpu_to_le32(state->gadget->lpm_capable?extension_attributes:0U),
	};
	const usb_composite_superspeed_capability superspeed={
		.bLength=sizeof(superspeed),
		.bDescriptorType=USB_DT_DEVICE_CAPABILITY,
		.bDevCapabilityType=3,
		.bmAttributes=0,
		.wSpeedsSupported=usb_cpu_to_le16(0x0f),
		.bFunctionalitySupport=1,
		.bU1DevExitLat = params.bU1devExitLat,
		.bU2DevExitLat = usb_cpu_to_le16(params.bU2DevExitLat),
	};
	const bool os=usb_composite_os_descriptor_present(state);
	const size_t os_length=usb_composite_os_descriptor_length(state);
	size_t total=sizeof(usb_bos_descriptor),offset;
	unsigned caps=0;
	usb_bos_descriptor bos;
	if(extension_present)total+=sizeof(extension),caps++;
	if(state->gadget->max_speed>=USB_SPEED_SUPER)total+=sizeof(superspeed),caps++;
	if(os)total+=sizeof(usb_composite_platform_capability),caps++;
	if(state->gadget->max_speed<USB_SPEED_SUPER&&!os)return ENOTSUP;
	if(total>UINT16_MAX||os_length>UINT16_MAX)return EOVERFLOW;
	if(!buffer||!length)return EINVAL;
	if(capacity<total)return ENOSPC;
	memzero(buffer,total);
	bos=(usb_bos_descriptor){
		.bLength=sizeof(bos),
		.bDescriptorType=USB_DT_BOS,
		.wTotalLength=usb_cpu_to_le16((uint16_t)total),
		.bNumDeviceCaps=(uint8_t)caps,
	};
	memcpy(buffer,&bos,sizeof(bos));
	offset=sizeof(bos);
	if(extension_present){
		memcpy((uint8_t*)buffer+offset,&extension,sizeof(extension));
		offset+=sizeof(extension);
	}
	if(state->gadget->max_speed>=USB_SPEED_SUPER){
		memcpy((uint8_t*)buffer+offset,&superspeed,sizeof(superspeed));
		offset+=sizeof(superspeed);
	}
	if(os){
		const usb_composite_platform_capability platform={
			.bLength=sizeof(platform),
			.bDescriptorType=USB_DT_DEVICE_CAPABILITY,
			.bDevCapabilityType=5,
			.bReserved=0,
			.dwWindowsVersion=usb_cpu_to_le32(0x06030000),
			.wMSOSDescriptorSetTotalLength=usb_cpu_to_le16((uint16_t)os_length),
			.bMS_VendorCode=1,
			.bAltEnumCode=0,
		};
		usb_composite_platform_capability capability=platform;
		memcpy(capability.UUID,uuid,sizeof(uuid));
		memcpy((uint8_t*)buffer+offset,&capability,sizeof(capability));
		offset+=sizeof(capability);
	}
	*length=offset;
	return 0;
}

static int composite_check_superspeed_companion(
	const usb_endpoint_descriptor*endpoint,const usb_ss_endpoint_comp_descriptor*companion
){
	unsigned exponent;
	if(companion->bMaxBurst>15U||
	   (endpoint->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)!=USB_ENDPOINT_XFER_BULK)
		return 0;
	exponent=companion->bmAttributes&0x1fU;
	if((companion->bmAttributes&~0x1fU)||usb_get_le16(&companion->wBytesPerInterval)||
	   exponent>8U)return EPROTO;
	return 0;
}

int usb_composite_add_superspeed_companions(void*buffer,size_t capacity,size_t*length){
	uint8_t*data=buffer;
	size_t offset=0;
	if(unlikely(!buffer||!length))return EINVAL;
	while(offset<*length){
		usb_descriptor_header*header=(usb_descriptor_header*)(data+offset);
		usb_endpoint_descriptor*endpoint;
		usb_ss_endpoint_comp_descriptor*companion;
		size_t descriptor_length;
		if(*length-offset<sizeof(*header))return EPROTO;
		descriptor_length=header->bLength;
		if(descriptor_length<sizeof(*header)||descriptor_length>*length-offset)return EPROTO;
		if(header->bDescriptorType==USB_DT_SS_ENDPOINT_COMP)return EPROTO;
		if(header->bDescriptorType!=USB_DT_ENDPOINT){offset+=descriptor_length;continue;}
		if(descriptor_length<sizeof(*endpoint))return EPROTO;
		offset+=descriptor_length;
		if(*length-offset>=sizeof(*header)&&data[offset+1]==USB_DT_SS_ENDPOINT_COMP){
			if(data[offset]!=sizeof(*companion)||*length-offset<sizeof(*companion))return EPROTO;
			companion=(usb_ss_endpoint_comp_descriptor*)(data+offset);
			endpoint=(usb_endpoint_descriptor*)((uint8_t*)header);
			if(composite_check_superspeed_companion(endpoint,companion))return EPROTO;
			offset+=sizeof(*companion);
			continue;
		}
		if(sizeof(*companion)>capacity-*length)return ENOSPC;
		endpoint=(usb_endpoint_descriptor*)((uint8_t*)header);
		memmove(data+offset+sizeof(*companion),data+offset,*length-offset);
		companion=(usb_ss_endpoint_comp_descriptor*)(data+offset);
		memzero(companion,sizeof(*companion));
		companion->bLength=sizeof(*companion);
		companion->bDescriptorType=USB_DT_SS_ENDPOINT_COMP;
		if((endpoint->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)!=USB_ENDPOINT_XFER_BULK)
			companion->wBytesPerInterval=endpoint->wMaxPacketSize;
		*length+=sizeof(*companion);
		offset+=sizeof(*companion);
	}
	return 0;
}

static int composite_configuration(
	usb_composite_state*state,uint8_t type,void*buffer,size_t capacity,
	size_t*length
){
	usb_config_descriptor*configuration=buffer;
	bool other=type==USB_DT_OTHER_SPEED_CONFIG;
	size_t used=sizeof(*configuration),fragment;
	int r;
	if(unlikely(!state||!buffer||!length))return EINVAL;
	if(capacity<sizeof(*configuration))return ENOSPC;
	memzero(configuration,sizeof(*configuration));
	configuration->bLength=sizeof(*configuration);
	configuration->bDescriptorType=type;
	configuration->bNumInterfaces=(uint8_t)state->interface_count;
	configuration->bConfigurationValue=1;
	configuration->iConfiguration=4;
	configuration->bmAttributes=USB_CONFIG_ATT_ONE;
	/* bMaxPower counts 8 mA units at SuperSpeed and 2 mA units below. */
	configuration->bMaxPower=usb_gadget_config_power(state->gadget)/(state->gadget->speed>=USB_SPEED_SUPER?8U:2U);
	for(unsigned index=0;index<state->function_count;index++){
		usb_function*function=&state->functions[index];
		fragment=0;
		r=function->driver->describe(
			function,state->gadget->speed,other,
			(uint8_t*)buffer+used,capacity-used,&fragment
		);
		if(r)return r;
		if(!fragment||fragment>capacity-used)return EPROTO;
		if(state->gadget->speed>=USB_SPEED_SUPER&&!other){
			r=usb_composite_add_superspeed_companions((uint8_t*)buffer+used,capacity-used,&fragment);
			if(r)return r;
		}
		used+=fragment;
	}
	if(used>UINT16_MAX)return EOVERFLOW;
	configuration->wTotalLength=usb_cpu_to_le16((uint16_t)used);
	*length=used;
	return 0;
}

#define COMPOSITE_SERIAL_DEFAULT "00000001"
#define COMPOSITE_SERIAL_INDEX 3U

static bool composite_serial_valid(const char*serial,size_t length){
	if(!length||length>=BOARD_SERIAL_MAX)return false;
	for(size_t index=0;index<length;index++)
		if(serial[index]<0x21||serial[index]>0x7e)return false;
	return true;
}

/*
 * The board serial as ABL derives it, so adb and fastboot report the same
 * number; then the device tree's serial-number; then a fixed default. It is
 * resolved at every request: storage that probes after the first enumeration
 * still names the device on the next one.
 */
static const char*composite_serial(void){
	static char serial[BOARD_SERIAL_MAX];
	const char*value;
	int node,length=0;
	if((value=board_serial()))return value;
	if(fdt_address&&(node=of_path_offset(fdt_address,"/"))>=0&&
		(value=fdt_getprop(fdt_address,node,"serial-number",&length))!=NULL){
		/* The property is a string, so its length counts the terminator. */
		if(length>0&&!value[length-1])length--;
		if(composite_serial_valid(value,(size_t)length)){
			memcpy(serial,value,(size_t)length);
			serial[length]=0;
			return serial;
		}
	}
	return COMPOSITE_SERIAL_DEFAULT;
}

static int composite_string(
	usb_composite_state*state,uint8_t index,uint16_t language,
	void*buffer,size_t capacity,size_t*length
){
	static const char*const strings[]={
		NULL,
		"AuxiliaryOS",
		"AuxiliaryOS Composite Gadget",
		NULL,
		"Composite configuration",
		"020000000001",
	};
	uint8_t*descriptor=buffer;
	const char*string;
	size_t string_length,total;
	if(unlikely(!buffer||!length))return EINVAL;
	if(!index){
		static const uint8_t languages[]={4,USB_DT_STRING,0x09,0x04};
		return composite_copy(languages,sizeof(languages),buffer,capacity,length);
	}
	if(index==0xee){
		if(!usb_composite_os_descriptor_present(state))return EINVAL;
		return usb_composite_copy_os_string(language,buffer,capacity,length);
	}
	if(language!=0x0409)return EINVAL;
	string=index==COMPOSITE_SERIAL_INDEX?composite_serial():
		index<ARRAY_SIZE(strings)?strings[index]:NULL;
	for(unsigned i=0;!string&&i<state->function_count;i++){
		usb_function*function=&state->functions[i];
		if(function->driver->get_string)string=function->driver->get_string(function,index);
	}
	if(!string)return EINVAL;
	string_length=strlen(string);
	total=2U+string_length*2U;
	if(total>UINT8_MAX||total>capacity)return ENOSPC;
	descriptor[0]=(uint8_t)total;
	descriptor[1]=USB_DT_STRING;
	for(size_t position=0;position<string_length;position++){
		descriptor[2U+position*2U]=(uint8_t)string[position];
		descriptor[3U+position*2U]=0;
	}
	*length=total;
	return 0;
}

int usb_composite_copy_descriptor(
	usb_composite_state*state,uint8_t type,uint8_t index,uint16_t language,
	void*buffer,size_t capacity,size_t*length
){
	if(unlikely(!state||!length))return EINVAL;
	*length=0;
	switch(type){
		case USB_DT_DEVICE:
			if(index||language)return EINVAL;
			return composite_device(state,buffer,capacity,length);
		case USB_DT_DEVICE_QUALIFIER:
			if(index||language)return EINVAL;
			if(state->gadget->speed>=USB_SPEED_SUPER)return ENOTSUP;
			return composite_qualifier(state,buffer,capacity,length);
		case USB_DT_CONFIG:
			if(index||language)return EINVAL;
			return composite_configuration(state,type,buffer,capacity,length);
		case USB_DT_OTHER_SPEED_CONFIG:
			if(index||language)return EINVAL;
			if(state->gadget->speed>=USB_SPEED_SUPER)return ENOTSUP;
			return composite_configuration(state,type,buffer,capacity,length);
		case USB_DT_BOS:
			if(index||language)return EINVAL;
			return composite_bos_descriptor(state,buffer,capacity,length);
		case USB_DT_STRING:
			return composite_string(state,index,language,buffer,capacity,length);
		default:return ENOTSUP;
	}
}
