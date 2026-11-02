/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/ipc/ipcbus.h>

static mutex diagnostics_lock=mutex_initiator("mm-diagnostics");
static ipcbus_kproperty*warnings_property;

static int warnings_read(ipcbus_writer*writer,const ipcbus_kread*read,void*private){
	(void)read;(void)private;
	ipcbus_write_int(writer,might_sleep_warning_count());
	return 0;
}

static int diagnostics_init(void){
	int r=0;
	mutex_lock_uninterruptible(&diagnostics_lock);
	if(!warnings_property)r=ipcbus_kproperty_create_lazy("/kernel/mm","AtomicSleepWarnings",
		IPCBUS_PROP_READONLY,0444,NULL,warnings_read,NULL,&warnings_property);
	mutex_unlock(&diagnostics_lock);
	return r;
}

REGISTER_IPCBUS_NAMESPACE(mm_diagnostics,"/kernel/mm",diagnostics_init);
