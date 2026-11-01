// SPDX-License-Identifier: LGPL-3.0-or-later
#ifndef TEST_PROVIDER_H
#define TEST_PROVIDER_H
#include<stdbool.h>
#include<stdint.h>
#include<ipcbus.h>
#include<initdata.h>

struct test_provider;

struct test_provider_ops{
	const char*name;
	size_t size;
	int(*configure)(struct test_provider*provider,ipcbus_view args);
	int(*inject)(struct test_provider*provider,ipcbus_view args);
	void(*write)(struct test_provider*provider,ipcbus_writer*writer);
	void(*revoke)(struct test_provider*provider);
	int(*register_input)(struct test_provider*provider,ipcbus_method_cb callback);
};

struct test_provider{
	const struct test_provider_ops*ops;
	void*data;
	int bus,state,changed;
	uint64_t owner,epoch,revision,time_ms;
	uint32_t seat,outputs[2];
	size_t output_count;
	bool active,revoked,lease_seen;
	char path[128],run[32];
};

extern bool test_provider_integer(ipcbus_view args,const char*key,int64_t min,int64_t max,int64_t*value);
extern bool test_provider_string(ipcbus_view args,const char*key,const char*expected);
extern void test_provider_int(ipcbus_writer*writer,const char*key,int64_t value);
extern void test_provider_bool(ipcbus_writer*writer,const char*key,bool value);
extern void test_provider_text(ipcbus_writer*writer,const char*key,const char*value);

#endif
