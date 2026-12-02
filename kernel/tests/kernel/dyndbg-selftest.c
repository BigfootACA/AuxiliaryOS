/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dyndbg-selftest"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/dyndbg.h>
#include <kernel/core/log.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/tests/selftest.h>

static dyndbg_site dyndbg_test_site cdecl_attr(section(".dyndbg"),used,
	aligned(sizeof(void *)))={
	.module="dyndbg-selftest",.file="kernel/tests/kernel/dyndbg-selftest.c",
	.function="dyndbg_test",.line=123,.format="dyndbg test format",.flags=0,
};
static char dyndbg_saved_cmdline[8192];

static void dyndbg_emit_probe(void){
	log_debug("dyndbg-disabled-overhead-probe");
}

static int dyndbg_probe_record(const log_record_info *record,void *priv){
	bool *found=priv;
	static const char text[]="dyndbg-disabled-overhead-probe";
	if(record->length>=sizeof(text)-1&&
		strstr(record->message,text))*found=true;
	return 0;
}

static bool dyndbg_probe_logged(uint64_t after){
	size_t count,lost;
	log_state state;
	bool found=false;
	(void)log_records_after(after,true,256,dyndbg_probe_record,&found,
		&count,&lost,&state);
	return found;
}

static int dyndbg_ipcbus_test(void){
	ipcbus_writer writer;
	const void *data;
	uint8_t *reply=malloc(IPCBUS_PROPERTY_MAX);
	size_t len,reply_len=0;
	uint64_t version=0;
	int32_t status=0;
	int r=ENOMEM;
	if(!reply)return ENOMEM;
	if((r=ipcbus_kproperty_get("/kernel/log","DynamicDebug",reply,
		IPCBUS_PROPERTY_MAX,&reply_len,&version)))goto out;
	ipcbus_view value=ipcbus_view_root(reply,reply_len,NULL);
	size_t listing_len=0;
	const char *listing=ipcbus_view_string(value,&listing_len);
	if(!listing||!listing_len||!strstr(listing,"dyndbg-selftest.c")){
		r=EIO;goto out;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_string(&writer,"file *dyndbg-selftest.c func dyndbg_emit_probe +p");
	r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kproperty_write("/kernel/log","DynamicDebug",data,len,0,&status);
	ipcbus_writer_fini(&writer);
	if(r||status<0)goto out;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_string(&writer,"file *dyndbg-selftest.c +x");
	r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kproperty_write("/kernel/log","DynamicDebug",data,len,0,&status);
	ipcbus_writer_fini(&writer);
	if(r!=EINVAL||status!=-EINVAL){r=EIO;goto out;}
	r=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_string(&writer,"file *dyndbg-selftest.c -p");
	if(!ipcbus_writer_finish(&writer,&data,&len))
		(void)ipcbus_kproperty_write("/kernel/log","DynamicDebug",data,len,0,&status);
	ipcbus_writer_fini(&writer);
out:
	free(reply);
	return r;
}

static int dyndbg_selftest(void){
	log_level saved=log_level_get();
	unsigned original=__atomic_load_n(&dyndbg_test_site.flags,__ATOMIC_ACQUIRE);
	size_t changed=0;
	int r=0;
	if(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_test line 123-124 "
		"module dyndbg-selftest format test +pflm",0,&changed)||!changed)
		r=EIO;
	if(!r&&!dyndbg_site_enabled(&dyndbg_test_site))r=EIO;
	if(!r&&(dyndbg_apply("file *dyndbg-selftest.c +x",0,&changed)!=EINVAL||
		!dyndbg_site_enabled(&dyndbg_test_site)))r=EIO;
	if(!r&&dyndbg_apply("line 124-123 +p",0,&changed)!=EINVAL)r=EIO;
	__atomic_store_n(&dyndbg_test_site.flags,0,__ATOMIC_RELEASE);
	cmdline_copy(dyndbg_saved_cmdline,sizeof(dyndbg_saved_cmdline));
	cmdline_set("dyndbg=\"file *dyndbg-selftest.c line 123 =p\"",0);
	dyndbg_cmdline_apply();
	if(!r&&(!dyndbg_site_enabled(&dyndbg_test_site)||
		__atomic_load_n(&dyndbg_test_site.flags,__ATOMIC_ACQUIRE)!=
		(DYNDBG_PRINT|DYNDBG_EXPLICIT)))r=EIO;
	cmdline_set(dyndbg_saved_cmdline,0);
	if(!r&&dyndbg_apply("file *dyndbg-selftest.c -p",0,&changed))r=EIO;
	if(!r&&dyndbg_site_enabled(&dyndbg_test_site))r=EIO;
	if(!r&&dyndbg_apply("file *dyndbg-selftest.c +p",0,&changed))r=EIO;
	if(!r&&dyndbg_apply("file *dyndbg-selftest.c =p",0,&changed))r=EIO;
	if(!r&&__atomic_load_n(&dyndbg_test_site.flags,__ATOMIC_ACQUIRE)!=
		(DYNDBG_PRINT|DYNDBG_EXPLICIT))r=EIO;
	__atomic_store_n(&dyndbg_test_site.flags,0,__ATOMIC_RELEASE);
	if(!r&&log_level_set(LOG_INFO))r=EIO;
	log_state state;
	log_state_get(&state);
	dyndbg_emit_probe();
	if(!r&&dyndbg_probe_logged(state.next_sequence-1))r=EIO;
	if(!r&&dyndbg_apply("file *dyndbg-selftest.c func dyndbg_emit_probe +p",0,&changed))r=EIO;
	log_state_get(&state);
	dyndbg_emit_probe();
	if(!r&&!dyndbg_probe_logged(state.next_sequence-1))r=EIO;
	if(!r&&dyndbg_apply("file *dyndbg-selftest.c func dyndbg_emit_probe -p",0,&changed))r=EIO;
	log_state_get(&state);
	dyndbg_emit_probe();
	if(!r&&dyndbg_probe_logged(state.next_sequence-1))r=EIO;
	__atomic_store_n(&dyndbg_test_site.flags,original,__ATOMIC_RELEASE);
	if(!r&&log_level_set(LOG_DEBUG))r=EIO;
	if(!r&&!dyndbg_site_enabled(&dyndbg_test_site))r=EIO;
	log_state_get(&state);
	dyndbg_emit_probe();
	if(!r&&!dyndbg_probe_logged(state.next_sequence-1))r=EIO;
	if(!r&&dyndbg_ipcbus_test())r=EIO;
	(void)log_level_set(saved);
	if(!r)log_info("dynamic debug query, range, invalid-input and loglevel tests passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(dyndbg,"dyndbg","dynamic debug query and call-site controls",
	dyndbg_selftest,SELFTEST_DEFAULT);
