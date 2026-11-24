// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "efi-tcg2-unavailable-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include "../../uefi/providers/tcg2/test.h"
#include <efi/protocols/tcg2.h>
#include <kernel/tests/selftest.h>

static void wait_discovery(efi_domain *domain)
{
	uintn_t flags = spinlock_lock_irqsave(&domain->discovery_lock);
	while (domain->discovery_present &&
	       (domain->discovery_pending || domain->discovery_running)) {
		if (wait_queue_wait_guarded_irqsave(&domain->discovery_wait,
				&domain->discovery_lock, &flags)) {
			spinlock_unlock_irqrestore(&domain->discovery_lock, flags);
			task_yield();
			flags = spinlock_lock_irqsave(&domain->discovery_lock);
		}
	}
	spinlock_unlock_irqrestore(&domain->discovery_lock, flags);
}

static int tcg2_unavailable_selftest(void)
{
	const efi_guid protocol = EFI_TCG2_PROTOCOL_GUID;
	efi_domain *domain = NULL;
	uintn_t handle = 0, interface = 0;
	uint64_t arguments[8] = {0};
	int result = EIO;

	efi_tcg2_test_inject_identity(UINT64_C(0x5443473254455354));
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain))
		goto out;
	wait_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_NOT_FOUND || handle) {
		log_error("FAIL: TCG2 is published for an injected TPM identity");
		goto out;
	}
	for (unsigned method = 0; method < 7; method++) {
		arguments[0] = interface;
		if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, method, arguments) !=
		    EFI_INVALID_PARAMETER) {
			log_error("FAIL: unavailable TCG2 method %u remains callable", method);
			goto out;
		}
	}
	log_info("EFI TCG2 injected-identity unavailable self test done: 8 passed, 0 failed");
	result = 0;
out:
	efi_tcg2_test_inject_identity(0);
	if (domain) {
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_unavailable, "efi-tcg2-unavailable",
			 "EFI TCG2 unavailable with injected TPM identity",
			 tcg2_unavailable_selftest, SELFTEST_EXPLICIT);
