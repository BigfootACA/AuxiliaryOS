/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_TEST_PRIVATE_H
#define KERNEL_TESTS_KEXEC_TEST_PRIVATE_H

#include"../../../kexec/kexec-private.h"
#include<kernel/tests/selftest.h>

typedef struct kexec_test_fixture{
	mm_pinned_region*memory;
	kexec_plan*plan;
}kexec_test_fixture;

typedef struct kexec_test_backend{
	int prepare_error;
	int quiesce_error;
	unsigned prepared;
	unsigned quiesced;
	unsigned rolled_back;
	unsigned released;
	bool views_valid;
	bool reentrant;
	completion*entered;
	completion*resume;
}kexec_test_backend;

extern const kexec_backend_ops kexec_test_ops;
extern bool kexec_check(bool success,const char*description);
extern bool kexec_fixture_create(kexec_test_fixture*fixture);
extern void kexec_fixture_destroy(kexec_test_fixture*fixture);
extern void kexec_test_resources(void);
extern void kexec_test_moves(void);
extern void kexec_test_transactions(void);
extern void kexec_test_reservation_commit(void);
extern void kexec_test_concurrent(void);
extern void kexec_test_inventory_contention(void);
extern void kexec_test_image(void);
extern void kexec_test_architecture(void);
extern void kexec_test_el2_banks(void);
extern void kexec_test_el2_roots(void);
extern void kexec_test_device_transactions(void);
extern void kexec_test_irq_lifetime(void);
extern void kexec_test_wait_preparation(void);

#endif
