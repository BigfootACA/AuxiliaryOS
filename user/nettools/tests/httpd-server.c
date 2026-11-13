/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../httpd.h"
static uint64_t reload_generation;
extern void httpd_test_reloaded(uint64_t generation,bool accepted,int error);
static void reload_snapshot(const ipcbus_value*value){
	int64_t generation=0;
	(void)ipcbus_value_as_int(ipcbus_value_get(value,"selftest_generation"),&generation);
	reload_generation=(uint64_t)generation;
}
#define HTTPD_SELFTEST_CONFIG(value) reload_snapshot(value)
#define HTTPD_SELFTEST_RELOADED(accepted) \
	httpd_test_reloaded(reload_generation,accepted,errno)
#include"../httpd.c"
