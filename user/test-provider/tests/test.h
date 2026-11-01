// SPDX-License-Identifier: LGPL-3.0-or-later
#ifndef TEST_PROVIDER_TEST_H
#define TEST_PROVIDER_TEST_H
#include<ipcbus.h>
#include<stdbool.h>
#include<stdint.h>

struct provider_test{
	int bus,lifetime;
	unsigned checks,failed,changes;
	bool ready,gone;
	uint64_t epoch;
	char path[128],inject_path[128],run[32],unit[64];
};

extern int provider_test_open(struct provider_test*test,const char*kind);
extern int provider_test_observe(struct provider_test*test,const char*kind);
extern int provider_test_close(struct provider_test*test);
extern void provider_test_expect(struct provider_test*test,bool pass,const char*assertion);
extern int provider_test_call(struct provider_test*test,const char*method,ipcbus_value*args,ipcbus_result*result);
extern ipcbus_value*provider_test_args(struct provider_test*test);
extern bool provider_test_int(ipcbus_view value,const char*key,int64_t expected);
extern bool provider_test_text(ipcbus_view value,const char*key,const char*expected);
extern bool provider_test_bool(ipcbus_view value,const char*key,bool expected);
extern bool provider_test_revision(ipcbus_result*result,uint64_t*revision);
extern int provider_test_configure(struct provider_test*test,const char*preset,ipcbus_result*reply);
extern void provider_test_denials(struct provider_test*test);
extern int provider_test_revoke(struct provider_test*test,ipcbus_result*reply);

#endif
