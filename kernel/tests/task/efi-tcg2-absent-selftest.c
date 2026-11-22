/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-tcg2-absent-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include <efi/protocols/tcg2.h>
#include <kernel/tests/selftest.h>

static int tcg2_absent_selftest(void)
{
	const efi_guid protocol_guid = EFI_TCG2_PROTOCOL_GUID;
	const efi_guid final_events_guid = EFI_TCG2_FINAL_EVENTS_TABLE_GUID;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	uintn_t interface = 0;
	bool final_events = false;
	int result;

	if (!domain)
		return ENOMEM;
	result = efi_execution_tables_create(domain);
	if (result)
		goto out;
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
	if (efi_protocol_first(domain, &protocol_guid, &interface) != EFI_NOT_FOUND || interface) {
		log_error("FAIL: TCG2/TrEE protocol is published without a TPM");
		result = EIO;
	}
	mutex_lock_uninterruptible(&domain->lock);
	for (size_t index = 0; index < domain->configuration_count; index++)
		if (!memcmp(&domain->configuration_guids[index], &final_events_guid,
			    sizeof(final_events_guid)))
			final_events = true;
	mutex_unlock(&domain->lock);
	if (final_events) {
		log_error("FAIL: TCG2 final events table is published without a TPM");
		result = EIO;
	}
	if (!result)
		log_info("EFI TCG2 no-TPM self test done: 2 passed, 0 failed");
out:
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_absent, "efi-tcg2-no-tpm", "EFI TCG2 absent TPM",
			 tcg2_absent_selftest, SELFTEST_EXPLICIT);
