/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_BOOT_TRACE_H
#define _AUX_BOOT_TRACE_H
#include<aux-log.h>
#include<errno.h>
#include<stdlib.h>
#include<stdint.h>

/* The kernel opts the boot service tree in when a ramoops trace was requested. */
static inline void aux_boot_milestone(const char*message){
	uint64_t buffer[48];
	ipcbus_result result={.timeout_ms=100};
	ipcbus_writer writer;
	int saved=errno,bus;
	if(!getenv("AUX_BOOT_TRACE"))return;
	bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MIN);
	if(bus>=0){
		ipcbus_writer_init(&writer,buffer,sizeof(buffer));
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"facility");ipcbus_write_int(&writer,1);
		ipcbus_write_key(&writer,"level");ipcbus_write_int(&writer,AUX_LOG_INFO);
		ipcbus_write_key(&writer,"message");ipcbus_write_string(&writer,message);
		ipcbus_write_map_end(&writer);
		if(ipcbus_call_method_writer(bus,"/kernel/log","Write",&writer,&result)>=0)
			ipcbus_result_release(bus,&result);
		ipcbus_writer_fini(&writer);
		(void)ipcbus_destroy(bus);
	}
	errno=saved;
}
#endif
