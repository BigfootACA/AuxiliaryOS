/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hash-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/hash.h>
#include <kernel/task/exec.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>

enum efi_hash_method {
	EFI_HASH_CREATE_CHILD,
	EFI_HASH_DESTROY_CHILD,
	EFI_HASH_GET_SIZE,
	EFI_HASH_HASH,
};

static unsigned int memory_access_calls;

static int deny_memory_access(exec_binding *binding, task *owner,
	mm_struct *mm, const exec_memory_access *access)
{
	(void)binding;
	(void)owner;
	(void)mm;
	(void)access;
	memory_access_calls++;
	return EIO;
}

static const exec_binding_ops deny_memory_access_ops = {
	.memory_access = deny_memory_access,
};

static int efi_hash_selftest(void)
{
	const efi_guid binding = EFI_HASH_SERVICE_BINDING_PROTOCOL_GUID;
	efi_domain *domain = efi_domain_create(9, EFI_EXECUTION_EL0);
	efi_domain *other = efi_domain_create(9, EFI_EXECUTION_EL0);
	uintn_t service = 0, page = 0, other_page = 0, child = 0, interface = 0;
	efi_guid algorithm = EFI_HASH_ALGORITHM_SHA256_GUID;
	uintn_t digest_size = 0;
	int result = EIO;

	if (!domain || !other || efi_execution_tables_create(domain) ||
		efi_execution_tables_create(other) ||
		efi_protocol_first(domain, &binding, &service) != EFI_SUCCESS || !service ||
		efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE, &page) ||
		efi_domain_allocate_owned(other, efi_bs_data, 1, VM_READ | VM_WRITE, &other_page))
		goto out;
	uint64_t create_args[] = { service, page + 256 };
	if (efi_provider_invoke(domain, EFI_PROVIDER_HASH, EFI_HASH_CREATE_CHILD,
		create_args) != EFI_SUCCESS ||
		mm_copy_from_user(domain->mm, &child, page + 256, sizeof(child)) || !child ||
		efi_protocol_lookup(domain, child, &gEfiHashProtocolGuid, &interface) != EFI_SUCCESS ||
		!interface)
		goto out;
	exec_binding deny_memory_access_binding = {
		.ops = &deny_memory_access_ops,
	};
	exec_binding *saved_binding = task_current()->exec_binding;
	task_current()->exec_binding = &deny_memory_access_binding;
	memory_access_calls = 0;
	efi_status boundary_status = efi_provider_invoke(domain, EFI_PROVIDER_HASH,
		EFI_HASH_GET_SIZE, (uint64_t[]){ interface,
			UINTN_MAX - sizeof(efi_guid) / 2, page + 128 });
	task_current()->exec_binding = saved_binding;
	if (boundary_status != EFI_INVALID_PARAMETER || memory_access_calls) {
		log_error("FAIL: Hash copies a GUID before validating its full range");
		goto out;
	}
	if (mm_copy_to_user(domain->mm, page + 64, &algorithm, sizeof(algorithm)) ||
		mm_copy_to_user(domain->mm, page + 128, &digest_size, sizeof(digest_size)) ||
		efi_provider_invoke(domain, EFI_PROVIDER_HASH, EFI_HASH_GET_SIZE,
			(uint64_t[]){ interface, page + 64, page + 128 }) != EFI_SUCCESS ||
		mm_copy_from_user(domain->mm, &digest_size, page + 128, sizeof(digest_size)) ||
		digest_size != 32)
		goto out;
	if (efi_provider_invoke(domain, EFI_PROVIDER_HASH, EFI_HASH_GET_SIZE,
		(uint64_t[]){ interface, UINTN_MAX - sizeof(efi_guid) / 2,
			page + 128 }) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: Hash GetHashSize accepts a wrapped GUID range");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_HASH, EFI_HASH_GET_SIZE,
		(uint64_t[]){ interface, other_page, page + 128 }) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: Hash GetHashSize accepts a foreign Runtime GUID");
		goto out;
	}
	log_info("EFI Hash boundary self test done: 3 passed, 0 failed");
	result = 0;
out:
	if (domain) {
		if (child)
			(void)efi_provider_invoke(domain, EFI_PROVIDER_HASH, EFI_HASH_DESTROY_CHILD,
				(uint64_t[]){ service, child });
		if (page)
			(void)efi_domain_free_owned(domain, page, 1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (other) {
		if (other_page)
			(void)efi_domain_free_owned(other, other_page, 1);
		(void)efi_domain_destroy(other);
		efi_domain_unref(other);
	}
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_hash, "efi-hash", "EFI legacy Hash protocol boundary",
	efi_hash_selftest, SELFTEST_EXPLICIT);
