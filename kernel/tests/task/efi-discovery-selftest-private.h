/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_EFI_DISCOVERY_SELFTEST_PRIVATE_H
#define KERNEL_TESTS_EFI_DISCOVERY_SELFTEST_PRIVATE_H

#include"../../uefi/execution/execution-private.h"
#include"../fs/fat-selftest/fat-selftest-private.h"
#include"../../../utils/efi-fixtures/discovery-contract.h"
#include<kernel/storage/block-registry.h>
#include<kernel/tests/selftest.h>

typedef struct efi_discovery_test_disk{
	fat_test_disk storage;
	const block_device_operations*original_ops;
	spinlock lock;
	wait_queue wait;
	unsigned reads;
	unsigned resets;
	bool gate_armed;
	bool gate_entered;
	bool gate_released;
	bool gate_waiting;
	bool reset_returned;
}efi_discovery_test_disk;

typedef enum efi_discovery_test_operation{
	EFI_DISCOVERY_TEST_DESTROY,
	EFI_DISCOVERY_TEST_TERMINATE,
	EFI_DISCOVERY_TEST_RESET,
}efi_discovery_test_operation;

typedef struct efi_discovery_test_job{
	efi_domain*domain;
	efi_discovery_test_disk*disk;
	efi_discovery_test_operation operation;
	volatile bool entered;
	volatile bool done;
	int result;
}efi_discovery_test_job;

extern bool efi_discovery_test_check(bool success,const char*description);
extern efi_discovery_test_disk*efi_discovery_test_disk_create(unsigned index);
extern int efi_discovery_test_disk_destroy(efi_discovery_test_disk*disk);
extern void efi_discovery_test_expose(efi_discovery_test_disk*disk);
extern void efi_discovery_test_gate_arm(efi_discovery_test_disk*disk);
extern void efi_discovery_test_gate_release(efi_discovery_test_disk*disk);
extern bool efi_discovery_test_gate_wait(efi_discovery_test_disk*disk);
extern unsigned efi_discovery_test_reads(efi_discovery_test_disk*disk);
extern bool efi_discovery_test_execute(efi_domain*domain,const char*path);
extern bool efi_discovery_test_contract(efi_domain*domain,discovery_contract*contract,uintn_t*address);
extern bool efi_discovery_test_observed(efi_domain*domain,unsigned wanted,discovery_contract*contract);
extern bool efi_discovery_test_state(efi_domain*domain,efi_domain_state wanted);
extern bool efi_discovery_test_idle(efi_domain*domain);
extern task*efi_discovery_test_job_start(efi_discovery_test_job*job);
extern bool efi_discovery_test_job_wait(efi_discovery_test_job*job);
extern void efi_discovery_lifecycle_tests(void);

#endif
