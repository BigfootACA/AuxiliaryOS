/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_EFI_BLOCK_SELFTEST_PRIVATE_H
#define KERNEL_TESTS_EFI_BLOCK_SELFTEST_PRIVATE_H

#include"efi-block-fixture.h"
#include"../../uefi/providers/block/block-private.h"
#include"../../uefi/providers/filesystem/filesystem-private.h"
#include<kernel/tests/selftest.h>

typedef struct efi_media_test_interfaces{
	uintn_t handle;
	uintn_t block;
	uintn_t block2;
	uintn_t disk;
	uintn_t disk2;
	efi_block_io_media media;
}efi_media_test_interfaces;

extern bool efi_block_test_check(bool success,const char*description);
extern bool efi_block_test_interfaces(efi_domain*domain,uint64_t id,efi_media_test_interfaces*interfaces);
extern efi_status efi_block_test_invoke(efi_domain*domain,efi_block_method method,const uint64_t*args);
extern bool efi_block_test_idle(efi_domain*domain);
extern bool efi_block_test_wait_gate(efi_block_fixture*fixture,block_fixture_slot slot);
extern bool efi_block_test_wait_status(efi_domain*domain,uintn_t token,efi_status wanted);
extern void efi_block_async_tests(efi_block_fixture*fixture,efi_domain*domain);
extern void efi_block_batch_tests(efi_block_fixture*fixture,efi_domain*domain);
extern void efi_block_filesystem_tests(void);

#endif
