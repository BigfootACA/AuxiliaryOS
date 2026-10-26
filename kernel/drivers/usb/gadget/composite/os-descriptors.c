/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/usb/usb.h>
#include"composite.h"

#define OS_VENDOR_CODE 0x01
#define OS_STRING_INDEX 0xee
#define OS_VENDOR_INDEX 0x07
#define OS_10_COMPAT_INDEX 0x04
#define OS_10_PROPERTY_INDEX 0x05

#define OS_20_SET_HEADER 0x00
#define OS_20_CONFIG_SUBSET 0x01
#define OS_20_FUNCTION_SUBSET 0x02
#define OS_20_COMPATIBLE_ID 0x03
#define OS_20_REGISTRY_PROPERTY 0x04

#define OS_PROPERTY_NAME "DeviceInterfaceGUIDs"
#define OS_REG_SZ 0x01
#define OS_REG_MULTI_SZ 0x07

typedef struct os_writer{
	uint8_t*data;
	size_t length;
}os_writer;

static uint8_t*os_put8(os_writer*writer,uint8_t value){
	writer->data[writer->length++]=value;
	return writer->data+writer->length;
}

static uint8_t*os_put16(os_writer*writer,uint16_t value){
	value=usb_cpu_to_le16(value);
	memcpy(writer->data+writer->length,&value,sizeof(value));
	writer->length+=sizeof(value);
	return writer->data+writer->length;
}

static uint8_t*os_put32(os_writer*writer,uint32_t value){
	value=usb_cpu_to_le32(value);
	memcpy(writer->data+writer->length,&value,sizeof(value));
	writer->length+=sizeof(value);
	return writer->data+writer->length;
}

static uint8_t*os_put_utf16(os_writer*writer,const char*text,bool nul){
	while(*text){
		os_put8(writer,(uint8_t)*text++);
		os_put8(writer,0);
	}
	if(nul){
		os_put8(writer,0);
		os_put8(writer,0);
	}
	return writer->data+writer->length;
}

static uint8_t*os_put_fixed(os_writer*writer,const char*text,size_t size){
	size_t length=text?strlen(text):0;
	if(length>size)length=size;
	memzero(writer->data+writer->length,size);
	if(length)memcpy(writer->data+writer->length,text,length);
	writer->length+=size;
	return writer->data+writer->length;
}

static bool os_function_present(const usb_function*function){
	const usb_os_descriptor*os;
	if(!function||!function->driver)return false;
	os=function->driver->os;
	if(!os)return false;
	return os->compatible_id||os->interface_guid;
}

static unsigned os_function_count(const usb_composite_state*state){
	unsigned count=0;
	if(!state)return 0;
	for(unsigned index=0;index<state->function_count;index++)
		if(os_function_present(&state->functions[index]))count++;
	return count;
}

static size_t os_property_length(const usb_os_descriptor*os,bool version_one){
	size_t base=version_one?14U:10U;
	if(!os||!os->interface_guid)return 0;
	return base+sizeof(OS_PROPERTY_NAME)*2U+(strlen(os->interface_guid)+2U)*2U;
}

static size_t os_function_length(const usb_function*function){
	const usb_os_descriptor*os=function->driver->os;
	size_t length=8U;
	if(os->compatible_id)length+=20U;
	length+=os_property_length(os,false);
	return length;
}

size_t usb_composite_os_descriptor_length(const usb_composite_state*state){
	unsigned count=os_function_count(state);
	size_t length=18U;
	if(!count)return 0;
	for(unsigned index=0;index<state->function_count;index++){
		const usb_function*function=&state->functions[index];
		if(os_function_present(function))length+=os_function_length(function);
	}
	return length;
}

bool usb_composite_os_descriptor_present(const usb_composite_state*state){
	return os_function_count(state)!=0;
}

int usb_composite_copy_os_string(
	uint16_t language,void*buffer,size_t capacity,size_t*length
){
	static const uint8_t descriptor[]={
		18,USB_DT_STRING,'M',0,'S',0,'F',0,'T',0,'1',0,'0',0,'0',0,
		OS_VENDOR_CODE,0,
	};
	if(!buffer||!length)return EINVAL;
	if(language&&language!=0x0409)return EINVAL;
	if(capacity<sizeof(descriptor))return ENOSPC;
	memcpy(buffer,descriptor,sizeof(descriptor));
	*length=sizeof(descriptor);
	return 0;
}

static void os_put_property(
	os_writer*writer,const usb_os_descriptor*os,bool version_one
){
	size_t name_length=sizeof(OS_PROPERTY_NAME)*2U;
	size_t data_length=(strlen(os->interface_guid)+2U)*2U;
	if(version_one){
		os_put32(writer,(uint32_t)os_property_length(os,true));
		os_put32(writer,OS_REG_MULTI_SZ);
		os_put16(writer,(uint16_t)name_length);
		os_put_utf16(writer,OS_PROPERTY_NAME,true);
		os_put32(writer,(uint32_t)data_length);
	}else{
		os_put16(writer,(uint16_t)os_property_length(os,false));
		os_put16(writer,OS_20_REGISTRY_PROPERTY);
		os_put16(writer,OS_REG_MULTI_SZ);
		os_put16(writer,(uint16_t)name_length);
		os_put_utf16(writer,OS_PROPERTY_NAME,true);
		os_put16(writer,(uint16_t)data_length);
	}
	os_put_utf16(writer,os->interface_guid,true);
	os_put16(writer,0);
}

static int os_copy_20(
	usb_composite_state*state,void*buffer,size_t capacity,size_t*length
){
	size_t total=usb_composite_os_descriptor_length(state);
	os_writer writer={.data=buffer};
	if(!total)return ENOENT;
	if(capacity<total)return ENOSPC;
	os_put16(&writer,10);
	os_put16(&writer,OS_20_SET_HEADER);
	os_put32(&writer,0x06030000);
	os_put16(&writer,(uint16_t)total);
	os_put16(&writer,8);
	os_put16(&writer,OS_20_CONFIG_SUBSET);
	os_put8(&writer,0);
	os_put8(&writer,0);
	os_put16(&writer,(uint16_t)(total-10U));
	for(unsigned index=0;index<state->function_count;index++){
		usb_function*function=&state->functions[index];
		const usb_os_descriptor*os=function->driver->os;
		size_t function_length;
		if(!os_function_present(function))continue;
		function_length=os_function_length(function);
		os_put16(&writer,8);
		os_put16(&writer,OS_20_FUNCTION_SUBSET);
		os_put8(&writer,function->first_interface);
		os_put8(&writer,0);
		os_put16(&writer,(uint16_t)function_length);
		if(os->compatible_id){
			os_put16(&writer,20);
			os_put16(&writer,OS_20_COMPATIBLE_ID);
			os_put_fixed(&writer,os->compatible_id,8);
			os_put_fixed(&writer,os->sub_compatible_id,8);
		}
		if(os->interface_guid)os_put_property(&writer,os,false);
	}
	if(writer.length!=total)return EPROTO;
	*length=total;
	return 0;
}

static int os_copy_10_compat(
	usb_composite_state*state,void*buffer,size_t capacity,size_t*length
){
	unsigned count=os_function_count(state);
	size_t total=16U+24U*count;
	os_writer writer={.data=buffer};
	if(!count)return ENOENT;
	if(capacity<total)return ENOSPC;
	os_put32(&writer,(uint32_t)total);
	os_put16(&writer,0x0100);
	os_put16(&writer,OS_10_COMPAT_INDEX);
	os_put8(&writer,(uint8_t)count);
	for(unsigned reserved=0;reserved<7;reserved++)os_put8(&writer,0);
	for(unsigned index=0;index<state->function_count;index++){
		usb_function*function=&state->functions[index];
		const usb_os_descriptor*os=function->driver->os;
		if(!os_function_present(function))continue;
		os_put8(&writer,function->first_interface);
		os_put8(&writer,1);
		os_put_fixed(&writer,os->compatible_id,8);
		os_put_fixed(&writer,os->sub_compatible_id,8);
		for(unsigned reserved=0;reserved<6;reserved++)os_put8(&writer,0);
	}
	if(writer.length!=total)return EPROTO;
	*length=total;
	return 0;
}

static int os_copy_10_property(
	usb_composite_state*state,uint8_t interface,
	void*buffer,size_t capacity,size_t*length
){
	const usb_os_descriptor*os=NULL;
	size_t property_length=0,total;
	os_writer writer={.data=buffer};
	for(unsigned index=0;index<state->function_count;index++){
		usb_function*function=&state->functions[index];
		if(function->first_interface!=interface||!os_function_present(function))continue;
		if(function->driver->os->interface_guid){
			os=function->driver->os;
			break;
		}
	}
	if(!os)return ENOENT;
	property_length=os_property_length(os,true);
	total=10U+property_length;
	if(capacity<total)return ENOSPC;
	os_put32(&writer,(uint32_t)total);
	os_put16(&writer,0x0100);
	os_put16(&writer,OS_10_PROPERTY_INDEX);
	os_put16(&writer,1);
	os_put_property(&writer,os,true);
	if(writer.length!=total)return EPROTO;
	*length=total;
	return 0;
}

static int os_copy_descriptor(
	usb_composite_state*state,uint8_t recipient,uint16_t value,uint16_t index,
	void*buffer,size_t capacity,size_t*length
){
	if(!state||!buffer||!length)return EINVAL;
	*length=0;
	if(index==OS_VENDOR_INDEX&&recipient==USB_RECIP_DEVICE&&!value)
		return os_copy_20(state,buffer,capacity,length);
	if(index==OS_10_COMPAT_INDEX&&recipient==USB_RECIP_DEVICE&&!(value>>8))
		return os_copy_10_compat(state,buffer,capacity,length);
	if(index==OS_10_PROPERTY_INDEX&&recipient==USB_RECIP_INTERFACE&&!(value>>8))
		return os_copy_10_property(state,(uint8_t)value,buffer,capacity,length);
	return ENOENT;
}

int usb_composite_vendor_request(
	usb_composite_state*state,const usb_ctrlrequest*request,
	void*buffer,size_t capacity,size_t*length
){
	uint8_t recipient;
	if(!request)return EINVAL;
	if(request->bRequest!=OS_VENDOR_CODE)return ENOTSUP;
	if(
		request->bRequestType!=(USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_DEVICE)&&
		request->bRequestType!=(USB_DIR_IN|USB_TYPE_VENDOR|USB_RECIP_INTERFACE)
	)
		return ENOTSUP;
	recipient=request->bRequestType&USB_RECIP_MASK;
	return os_copy_descriptor(
		state,recipient,usb_get_le16(&request->wValue),
		usb_get_le16(&request->wIndex),buffer,capacity,length
	);
}
