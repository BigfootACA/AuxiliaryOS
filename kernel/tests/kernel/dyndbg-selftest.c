/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dyndbg-selftest"
#include <defines.h>
#include <errno.h>
#include <kernel/core/dyndbg.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

static dyndbg_site dyndbg_test_site cdecl_attr(section(".dyndbg"),used,
	aligned(sizeof(void *)))={
	.module="dyndbg-selftest",.file="kernel/tests/kernel/dyndbg-selftest.c",
	.function="dyndbg_test",.line=123,.format="dyndbg test format",.flags=0,
};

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
	if(!r&&dyndbg_apply("file *dyndbg-selftest.c -p",0,&changed))r=EIO;
	if(!r&&dyndbg_site_enabled(&dyndbg_test_site))r=EIO;
	__atomic_store_n(&dyndbg_test_site.flags,0,__ATOMIC_RELEASE);
	if(!r&&log_level_set(LOG_DEBUG))r=EIO;
	if(!r&&!dyndbg_site_enabled(&dyndbg_test_site))r=EIO;
	(void)log_level_set(saved);
	__atomic_store_n(&dyndbg_test_site.flags,original,__ATOMIC_RELEASE);
	if(!r)log_info("dynamic debug query, range, invalid-input and loglevel tests passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(dyndbg,"dyndbg","dynamic debug query and call-site controls",
	dyndbg_selftest,SELFTEST_DEFAULT);
