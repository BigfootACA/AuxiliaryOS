/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "klog-object"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/kobject-bus.h>
#include "persist-private.h"

#define KLOG_OBJECT_PATH "/kernel/log/persist"

static int klog_property_read(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	return klog_persist_property_read(w,id);
}

#define KLOG_PROPERTY(_name,_type,_id) \
	{.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=0444,.lazy=true,.get=klog_property_read}

static const kobject_bus_property klog_properties[]={
	KLOG_PROPERTY("Enabled",BOOL,KLOG_PROP_ENABLED),
	KLOG_PROPERTY("Filename",STRING,KLOG_PROP_FILENAME),
	KLOG_PROPERTY("WrittenBytes",INTEGER,KLOG_PROP_WRITTEN),
	KLOG_PROPERTY("Dropped",INTEGER,KLOG_PROP_DROPPED),
	KLOG_PROPERTY("LastError",INTEGER,KLOG_PROP_LAST_ERROR),
	KLOG_PROPERTY("QuotaBytes",INTEGER,KLOG_PROP_QUOTA),
	KLOG_PROPERTY("KeepBoots",INTEGER,KLOG_PROP_KEEP),
	KLOG_PROPERTY("Directory",STRING,KLOG_PROP_DIRECTORY),
};

static const kobject_bus_desc klog_desc={
	.properties=klog_properties,
	.nproperties=ARRAY_SIZE(klog_properties),
};

static void klog_object_init(void){
	kobject_bus*bus=NULL;
	int r=kobject_bus_register(KLOG_OBJECT_PATH,&klog_desc,NULL,&bus);
	if(r)log_error("klog-persist object: %s",strerror(r));
}
REGISTER_TASK_INIT(klog_object_init);
