/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/security/attrs.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/core/kernel.h>
#include <kernel/task/task.h>

static int security_modules_read(ipcbus_writer *writer,const ipcbus_kread *read,void *private)
{
	(void)read;(void)private;
	ipcbus_write_array_begin(writer);
	for(size_t i=0;i<security_module_count();i++){
		const struct security_module *module=security_module_at(i);
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"id");ipcbus_write_int(writer,module->ops->id);
		ipcbus_write_key(writer,"name");ipcbus_write_string(writer,module->name);
		ipcbus_write_map_end(writer);
	}
	return ipcbus_write_array_end(writer);
}

static int security_attr_method(ipcbus_kcall *call,void *private)
{
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t attr,id;
	if(!ipcbus_view_int(ipcbus_view_get(request,"attr"),&attr)||attr<=0||attr>UINT32_MAX||
		!ipcbus_view_int(ipcbus_view_get(request,"id"),&id)||id<0)return -EINVAL;
	/* Kernel methods execute in the invoking task's context. */
	struct task *task=task_current();
	if(!task||!ipcbus_kcall_mm(call)||task->mm!=ipcbus_kcall_mm(call))return -EACCES;
	if(private){
		size_t size;
		const void *value=ipcbus_view_blob(ipcbus_view_get(request,"value"),&size);
		if(!value)return -EINVAL;
		return -security_attr_set(task,id,(unsigned)attr,value,size,0);
	}
	void *value=NULL;
	size_t size=UINT32_MAX;
	uint64_t flags;
	int error=security_attr_get(task,id,(unsigned)attr,&value,&size,&flags);
	if(error)return -error;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	error=ipcbus_write_blob(&writer,value,size);
	const void *data;
	size_t length;
	if(!error)error=ipcbus_writer_finish(&writer,&data,&length);
	if(!error)error=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	free(value);
	return -error;
}

static void security_object_init(void)
{
	ipcbus_kproperty *property;
	ipcbus_kmethod *method;
	int error=ipcbus_kproperty_create_lazy("/kernel/security","Modules",IPCBUS_PROP_READONLY,0444,
		NULL,security_modules_read,NULL,&property);
	if(!error)error=ipcbus_kmethod_create_group("/kernel/security","GetSelfAttr",0,0,0700,security_attr_method,NULL,&method);
	if(!error)error=ipcbus_kmethod_create_group("/kernel/security","SetSelfAttr",0,0,0700,security_attr_method,(void*)1,&method);
	PANIC_IF(error,"cannot publish security interfaces");
}
REGISTER_TASK_INIT(security_object_init);
