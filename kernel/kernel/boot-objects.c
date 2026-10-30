/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "boot-objects"
#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/system-state.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/time/rtc.h>
#if defined(HAVE_efi_runtime)
#include<efi/efi_spec.h>
#include<kernel/firmware/efi-rt.h>
#endif

#define BOOT_PATH "/kernel/boot"

enum{
	BOOT_PROP_BOOT_ID,BOOT_PROP_COMMAND_LINE,BOOT_PROP_COMMAND_LINE_PUBLIC,
	BOOT_PROP_BOOT_TIME,BOOT_PROP_MODE,BOOT_PROP_FIRMWARE,BOOT_PROP_CAPABILITIES,
};

static char boot_id[37];
static char boot_mode[16];
static char firmware_type[16];
static char firmware_version[24];
static bool firmware_have_version;
static bool boot_time_tried,boot_time_have;
static int64_t boot_time_unix;

static const char*const public_keys[]={
	"console","earlycon","loglevel","root","rootfstype","rootwait",
	"ro","rw","init","rdinit","usb_gadget_functions",
};

static bool public_key(const char*token,size_t len){
	const char*equal=memchr(token,'=',len);
	size_t key=equal?(size_t)(equal-token):len;
	for(size_t i=0;i<ARRAYLEN(public_keys);i++)
		if(strlen(public_keys[i])==key&&!memcmp(token,public_keys[i],key))return true;
	return false;
}

static char*boot_public_cmdline(void){
	const char*raw=cmdline_get()?:"";
	size_t length=strlen(raw);
	char*out=malloc(length+1);
	if(!out)return NULL;
	size_t used=0;
	for(size_t at=0;at<length;){
		while(at<length&&raw[at]==' ')at++;
		size_t start=at;
		while(at<length&&raw[at]!=' ')at++;
		size_t len=at-start;
		if(!len||!public_key(raw+start,len))continue;
		if(used)out[used++]=' ';
		memcpy(out+used,raw+start,len);
		used+=len;
	}
	out[used]=0;
	return out;
}

static int boot_write_boot_id(ipcbus_writer*w){
	return ipcbus_write_string(w,boot_id);
}

static int boot_write_command_line(ipcbus_writer*w){
	return ipcbus_write_string(w,cmdline_get()?:"");
}

static int boot_write_public_command_line(ipcbus_writer*w){
	char*public=boot_public_cmdline();
	if(!public)return ENOMEM;
	int r=ipcbus_write_string(w,public);
	free(public);
	return r;
}

static int boot_write_boot_time(ipcbus_writer*w){
	if(!boot_time_tried){
		boot_time_tried=true;
		timespec rtc;
		if(!rtc_read_time(&rtc)){
			boot_time_unix=rtc.tv_sec-(int64_t)(system_sample_ns()/1000000000ULL);
			boot_time_have=true;
		}
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"unix_sec");
	if(boot_time_have)ipcbus_write_int(w,boot_time_unix);else ipcbus_write_null(w);
	ipcbus_write_key(w,"monotonic_ns");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	return 0;
}

static int boot_write_mode(ipcbus_writer*w){
	return ipcbus_write_string(w,boot_mode);
}

static int boot_write_firmware(ipcbus_writer*w){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"type");ipcbus_write_string(w,firmware_type);
	ipcbus_write_key(w,"version");
	if(firmware_have_version)ipcbus_write_string(w,firmware_version);
	else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return 0;
}

static int boot_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={
		"BootId","CommandLine","CommandLinePublic","BootTime","Mode",
		"Firmware","Capabilities",
	};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"public_command_line_keys");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(public_keys);i++)ipcbus_write_string(w,public_keys[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	return 0;
}

static int boot_property_read(ipcbus_writer*w,void*data,unsigned int id){
	(void)data;
	switch(id){
		case BOOT_PROP_BOOT_ID:return boot_write_boot_id(w);
		case BOOT_PROP_COMMAND_LINE:return boot_write_command_line(w);
		case BOOT_PROP_COMMAND_LINE_PUBLIC:return boot_write_public_command_line(w);
		case BOOT_PROP_BOOT_TIME:return boot_write_boot_time(w);
		case BOOT_PROP_MODE:return boot_write_mode(w);
		case BOOT_PROP_FIRMWARE:return boot_write_firmware(w);
		case BOOT_PROP_CAPABILITIES:return boot_write_capabilities(w);
		default:return EINVAL;
	}
}

static const kobject_bus_property boot_properties[]={
#define PROP(_name,_type,_id,_mode) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=(_mode),.get=boot_property_read,.lazy=true}
	PROP("BootId",STRING,BOOT_PROP_BOOT_ID,0444),
	PROP("CommandLine",STRING,BOOT_PROP_COMMAND_LINE,0400),
	PROP("CommandLinePublic",STRING,BOOT_PROP_COMMAND_LINE_PUBLIC,0444),
	PROP("BootTime",MAP,BOOT_PROP_BOOT_TIME,0444),
	PROP("Mode",STRING,BOOT_PROP_MODE,0444),
	PROP("Firmware",MAP,BOOT_PROP_FIRMWARE,0444),
	PROP("Capabilities",MAP,BOOT_PROP_CAPABILITIES,0444),
};
static const kobject_bus_desc boot_desc={
	.properties=boot_properties,.nproperties=ARRAY_SIZE(boot_properties),
};

static void boot_id_generate(void){
	uint8_t raw[16];
	if(hwrng_read_random(raw,sizeof(raw),false)){
		log_error("generate boot id failed");
		return;
	}
	raw[6]=(raw[6]&0x0f)|0x40;
	raw[8]=(raw[8]&0x3f)|0x80;
	snprintf(boot_id,sizeof(boot_id),
		"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		raw[0],raw[1],raw[2],raw[3],raw[4],raw[5],raw[6],raw[7],
		raw[8],raw[9],raw[10],raw[11],raw[12],raw[13],raw[14],raw[15]);
}

static void boot_firmware_capture(void){
#if defined(HAVE_efi_runtime)
	if(efi_rt.st){
		strlcpy(boot_mode,"uefi",sizeof(boot_mode));
		strlcpy(firmware_type,"uefi",sizeof(firmware_type));
		snprintf(firmware_version,sizeof(firmware_version),"0x%08x",efi_rt.st->firmware_revision);
		firmware_have_version=true;
		return;
	}
#endif
	if(fdt_address){
		strlcpy(boot_mode,"fdt",sizeof(boot_mode));
		strlcpy(firmware_type,"device-tree",sizeof(firmware_type));
	}else{
		strlcpy(boot_mode,"unknown",sizeof(boot_mode));
		strlcpy(firmware_type,"unknown",sizeof(firmware_type));
	}
}

static void boot_objects_init(void){
	kobject_bus*bus=NULL;
	boot_id_generate();
	boot_firmware_capture();
	int r=kobject_bus_register(BOOT_PATH,&boot_desc,NULL,&bus);
	if(r){log_error("boot objects: %s",strerror(r));return;}
}
REGISTER_TASK_INIT(boot_objects_init);
