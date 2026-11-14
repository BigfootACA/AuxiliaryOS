/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-object"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/kexec-linux.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/ipc/kobject-bus.h>
#include <kernel/ns/capable.h>

#define KEXEC_PATH "/kernel/kexec"

enum{
	KEXEC_PROP_LOADED,KEXEC_PROP_CRASH_LOADED,KEXEC_PROP_IMAGE,KEXEC_PROP_CAPABILITIES,
};

static kobject_bus*kexec_bus;

static int kexec_write_loaded(ipcbus_writer*w,void*data,unsigned id){
	kexec_linux_status status;
	(void)data;
	(void)id;
	kexec_linux_status_get(&status);
	return ipcbus_write_bool(w,status.loaded);
}

static int kexec_write_crash_loaded(ipcbus_writer*w,void*data,unsigned id){
	kexec_linux_status status;
	(void)data;
	(void)id;
	kexec_linux_status_get(&status);
	return ipcbus_write_bool(w,status.crash_loaded);
}

static void kexec_write_capabilities(ipcbus_writer*w){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"segments");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"file_load");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"unload");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"execute");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"crash");ipcbus_write_bool(w,false);
	ipcbus_write_map_end(w);
}

static int kexec_image_read(ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id){
	kexec_linux_status status;
	(void)data;
	(void)id;
	kexec_linux_status_get(&status);
	bool allowed = !read || read->kernel ||
		       (read->ptrace.valid &&
			(read->ptrace.effective & (1ULL << NS_CAP_SYS_ADMIN)));
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,status.generation);
	ipcbus_write_key(w,"arch");
	if(status.arch)ipcbus_write_string(w,status.arch);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"entry");
	if (allowed && status.entry_valid)
		ipcbus_write_blob(w, &status.entry, sizeof(status.entry));
	else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return 0;
}

static int kexec_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id){
	(void)read;
	(void)data;
	(void)id;
	kexec_write_capabilities(w);
	return 0;
}

static const kobject_bus_property kexec_properties[]={
	{.name="Loaded",.type=IPCBUS_TYPE_BOOL,.id=KEXEC_PROP_LOADED,.mode=0444,.lazy=true,.get=kexec_write_loaded},
	{.name="CrashLoaded",.type=IPCBUS_TYPE_BOOL,.id=KEXEC_PROP_CRASH_LOADED,.mode=0444,.lazy=true,.get=kexec_write_crash_loaded},
	{.name="Image",.type=IPCBUS_TYPE_MAP,.id=KEXEC_PROP_IMAGE,.mode=0444,.lazy=true,.get_cred=kexec_image_read},
	{.name="Capabilities",.type=IPCBUS_TYPE_MAP,.id=KEXEC_PROP_CAPABILITIES,.mode=0444,.lazy=true,.get_cred=kexec_capabilities_read},
};
static const kobject_bus_desc kexec_desc={
	.properties=kexec_properties,.nproperties=ARRAY_SIZE(kexec_properties),
};

static void kexec_changed(void*context){
	int r;
	(void)context;
	if(!kexec_bus)return;
	r=kobject_bus_update(kexec_bus,KEXEC_PROP_IMAGE);
	if(!r)r=kobject_bus_update(kexec_bus,KEXEC_PROP_LOADED);
	if(!r)r=kobject_bus_update(kexec_bus,KEXEC_PROP_CRASH_LOADED);
	if(r)log_warn("cannot publish kexec image state: %s",strerror(r));
}

static void kexec_object_init(void){
	int r=kobject_bus_register(KEXEC_PATH,&kexec_desc,NULL,&kexec_bus);
	if(r){
		log_warn("cannot publish kexec object: %s",strerror(r));
		return;
	}
	kexec_linux_set_observer(kexec_changed,NULL);
}
KERNEL_CONSTRUCTOR(kexec_object_init);
