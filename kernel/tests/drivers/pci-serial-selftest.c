/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pci-serial-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/serial/pci-serial-internal.h"

static device test_backend;
static int unregister_result;
static unsigned release_count;

static int test_unregister(device*backend){
	return backend==&test_backend?unregister_result:EINVAL;
}

static void test_release(device*backend){
	if(backend==&test_backend)release_count++;
}

static int pci_serial_selftest(void){
	int r;
	unregister_result=EBUSY;
	release_count=0;
	r=pci_serial_release_unregistered(
		&test_backend,test_unregister,test_release);
	if(r!=EBUSY||release_count){
		log_error("FAIL: keep a serial backend when unregister is refused");
		return EIO;
	}
	unregister_result=0;
	r=pci_serial_release_unregistered(
		&test_backend,test_unregister,test_release);
	if(r||release_count!=1){
		log_error("FAIL: release a serial backend after unregister succeeds");
		return EIO;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(pci_serial,"pci-serial-remove",
	"PCI serial backend removal retry",pci_serial_selftest,SELFTEST_DEFAULT);
