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

static int debug_yield_fail(device_debug_yield*hook){
	(void)hook;
	return EIO;
}

/* Two register windows, as a controller with its glue block would report. */
static size_t debug_yield_two_windows(device_debug_yield*hook,device_debug_mmio*windows,size_t max){
	static const device_debug_mmio mine[2]={{0x1000000,0x10000},{0x2000000,0x1000}};
	size_t n=0;
	(void)hook;
	for(;n<max&&n<2;n++)windows[n]=mine[n];
	return n;
}

/* Only yielded devices report windows, each within the room it is given. */
static int debug_yield_mmio_selftest(void){
	device_debug_yield with={.name="debug-yield-mmio",.yield=debug_yield_test_yield,
		.restore=debug_yield_test_restore,.mmio=debug_yield_two_windows};
	device_debug_yield without={.name="debug-yield-plain",.yield=debug_yield_test_yield,
		.restore=debug_yield_test_restore};
	device_debug_yield refusing={.name="debug-yield-refusing",.yield=debug_yield_fail,
		.restore=debug_yield_test_restore,.mmio=debug_yield_two_windows};
	device_debug_mmio w[DEVICE_DEBUG_MMIO_MAX];
	int r=0;
	if(device_debug_yield_register(&with)||device_debug_yield_register(&without))return EIO;
	if(device_debug_yield_mmio(w,DEVICE_DEBUG_MMIO_MAX))r=EIO;	/* nothing yielded yet */
	if(device_debug_yield_begin()==0)r=EIO;
	if(device_debug_yield_mmio(w,DEVICE_DEBUG_MMIO_MAX)!=2||w[0].base!=0x1000000||w[1].size!=0x1000)r=EIO;
	if(device_debug_yield_mmio(w,1)!=1||w[0].base!=0x1000000)r=EIO;
	if(device_debug_yield_mmio(w,0)||device_debug_yield_mmio(NULL,4))r=EIO;
	device_debug_yield_end();
	if(device_debug_yield_mmio(w,DEVICE_DEBUG_MMIO_MAX))r=EIO;	/* restored: nothing to drive */
	(void)device_debug_yield_unregister(&with);
	(void)device_debug_yield_unregister(&without);
	if(device_debug_yield_register(&refusing))return EIO;
	(void)device_debug_yield_begin();
	if(device_debug_yield_mmio(w,DEVICE_DEBUG_MMIO_MAX))r=EIO;	/* it refused to yield */
	device_debug_yield_end();
	(void)device_debug_yield_unregister(&refusing);
	if(r)log_error("FAIL: debug-yield register windows");
	return r;
}

REGISTER_DRIVER_SELFTEST(debug_yield_mmio,"debug-yield-mmio",
	"register windows of yielded boot debug devices",
	debug_yield_mmio_selftest,SELFTEST_EXPLICIT);

REGISTER_DRIVER_SELFTEST(debug_yield_refcount,"debug-yield-refcount",
	"reference-counted boot debugger yield intervals",
	debug_yield_refcount_selftest,SELFTEST_EXPLICIT);
