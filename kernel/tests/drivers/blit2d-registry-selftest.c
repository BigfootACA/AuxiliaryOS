/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "blit2d-registry-selftest"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>

static const char*const blit2d_test_names[]={
	"blit2d-test-0","blit2d-test-1","blit2d-test-2","blit2d-test-3",
	"blit2d-test-4","blit2d-test-5","blit2d-test-6","blit2d-test-7",
};
static const blit2d_ops blit2d_test_ops={0};
static blit2d_engine blit2d_test_engines[ARRAYLEN(blit2d_test_names)];

static int blit2d_registry_selftest(void){
	blit2d_engine duplicate={.name=blit2d_test_names[0],.ops=&blit2d_test_ops};
	int r=0;
	for(size_t i=0;i<ARRAYLEN(blit2d_test_engines);i++){
		blit2d_engine*engine=&blit2d_test_engines[i];
		if(!engine->registered)*engine=(blit2d_engine){.name=blit2d_test_names[i],.ops=&blit2d_test_ops};
		if((r=blit2d_engine_register(engine))!=0)goto out;
	}
	int duplicate_result=blit2d_engine_register(&duplicate);
	if(duplicate_result!=EEXIST){
		if(!duplicate_result)blit2d_engine_unregister(&duplicate);
		r=EFAULT;
		goto out;
	}
	for(size_t i=0;i<ARRAYLEN(blit2d_test_engines);i++)
		if(blit2d_engine_get(blit2d_test_names[i])!=&blit2d_test_engines[i]){
			r=EFAULT;
			goto out;
		}
out:
	for(size_t i=ARRAYLEN(blit2d_test_engines);i>0;i--)
		blit2d_engine_unregister(&blit2d_test_engines[i-1U]);
	if(!r&&blit2d_engine_get(blit2d_test_names[0]))r=EFAULT;
	if(!r&&(r=blit2d_engine_register(&blit2d_test_engines[0]))==0){
		blit2d_engine_unregister(&blit2d_test_engines[0]);
		if(
			blit2d_test_engines[0].registered||blit2d_test_engines[0].unregistering||
			blit2d_test_engines[0].next||blit2d_test_engines[0].previous
		)r=EFAULT;
	}
	if(r)log_error("blit2d dynamic registry self test failed: %s",strerror(r));
	return r;
}

REGISTER_DRIVER_SELFTEST(
	blit2d_registry,"blit2d-registry","blit2d dynamic registry self test",
	blit2d_registry_selftest,SELFTEST_DEFAULT
);
