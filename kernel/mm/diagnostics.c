/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/oom.h>
#include"vmscan.h"

static mutex diagnostics_lock=mutex_initiator("mm-diagnostics");
static ipcbus_kproperty*warnings_property;
static ipcbus_kproperty*active_property,*inactive_property,*direct_property,*kswapd_property,*oom_property;

static int warnings_read(ipcbus_writer*writer,const ipcbus_kread*read,void*private){
	(void)read;(void)private;
	ipcbus_write_int(writer,might_sleep_warning_count());
	return 0;
}

static int reclaim_read(ipcbus_writer*writer,const ipcbus_kread*read,void*private){
	(void)read;
	ipcbus_write_int(writer,mm_file_lru_stat((enum file_lru_stat)(uintptr_t)private));
	return 0;
}

static int oom_read(ipcbus_writer*writer,const ipcbus_kread*read,void*private){
	(void)read;(void)private;
	ipcbus_write_int(writer,oom_event_count());
	return 0;
}

static int add_property(const char*name,ipcbus_kproperty_read_fn read,void*private,ipcbus_kproperty**out){
	if(*out)return 0;
	return ipcbus_kproperty_create_lazy("/kernel/mm",name,IPCBUS_PROP_READONLY,0444,NULL,read,private,out);
}

static int diagnostics_init(void){
	mutex_lock_uninterruptible(&diagnostics_lock);
	int r=add_property("AtomicSleepWarnings",warnings_read,NULL,&warnings_property);
	if(!r)r=add_property("FileActivePages",reclaim_read,(void*)(uintptr_t)FILE_LRU_ACTIVE,&active_property);
	if(!r)r=add_property("FileInactivePages",reclaim_read,(void*)(uintptr_t)FILE_LRU_INACTIVE,&inactive_property);
	if(!r)r=add_property("FileReclaimedDirect",reclaim_read,(void*)(uintptr_t)FILE_LRU_DIRECT,&direct_property);
	if(!r)r=add_property("FileReclaimedKswapd",reclaim_read,(void*)(uintptr_t)FILE_LRU_KSWAPD,&kswapd_property);
	if(!r)r=add_property("OomEvents",oom_read,NULL,&oom_property);
	mutex_unlock(&diagnostics_lock);
	return r;
}

REGISTER_IPCBUS_NAMESPACE(mm_diagnostics,"/kernel/mm",diagnostics_init);
