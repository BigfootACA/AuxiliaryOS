/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned yield_calls;
static unsigned restore_calls;

static int debug_yield_test_yield(device_debug_yield*hook){
	(void)hook;
	yield_calls++;
	return 0;
}

static void debug_yield_test_restore(device_debug_yield*hook){
	(void)hook;
	restore_calls++;
}

static int debug_yield_refcount_selftest(void){
	device_debug_yield hook={
		.name="debug-yield-selftest",
		.yield=debug_yield_test_yield,
		.restore=debug_yield_test_restore,
	};
	int r;
	yield_calls=restore_calls=0;
	r=device_debug_yield_register(&hook);
	if(r)return r;
	if(device_debug_yield_begin()==0||yield_calls!=1){
		r=EIO;
		goto out;
	}
	if(device_debug_yield_begin()==0||yield_calls!=1||restore_calls){
		r=EIO;
		goto out_end;
	}
	device_debug_yield_end();
	if(restore_calls){
		r=EIO;
		goto out;
	}
	device_debug_yield_end();
	if(restore_calls!=1)r=EIO;
out:
	if(device_debug_yield_unregister(&hook)&&!r)r=EIO;
	return r;
out_end:
	device_debug_yield_end();
	device_debug_yield_end();
	goto out;
}

REGISTER_DRIVER_SELFTEST(debug_yield_refcount,"debug-yield-refcount",
	"reference-counted boot debugger yield intervals",
	debug_yield_refcount_selftest,SELFTEST_EXPLICIT);
