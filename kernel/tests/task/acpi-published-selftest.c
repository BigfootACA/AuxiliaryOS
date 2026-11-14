/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Validates the ACPI table set the platform published, the way a Linux
 * guest reads it at boot: the root pointer points at a root table, every
 * table inside it is complete and checksummed, and the FADT points at the
 * DSDT.
 */

#define TAG "acpi-published-test"
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include"acpi-generation-selftest/test-private.h"
#include<kernel/firmware/acpi.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void published_tests(void){
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(!snapshot){
		log_info("no published ACPI table set on this platform; the published test is skipped");
		return;
	}
	unsigned failures=acpi_test_walk_tables(snapshot,0x70000000,check);
	check(!failures,"the published table set reads like a guest table set");
	acpi_snapshot_unref(snapshot);
}

static int acpi_published_selftest(void){
	passed=failed=0;
	published_tests();
	log_info("ACPI published table self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(acpi_published,"acpi-published","ACPI published table self test",acpi_published_selftest,SELFTEST_DEFAULT);
