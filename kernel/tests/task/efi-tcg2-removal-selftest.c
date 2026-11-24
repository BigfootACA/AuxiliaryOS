#define TAG "efi-tcg2-removal-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include <efi/protocols/tcg2.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/tests/selftest.h>

/* Restore after TCG2 event history and Final Events are implemented. */
#if defined(CONFIG_EFI_TCG2_MEASURED_BOOT)

static int tcg2_removal_selftest(void)
{
	const efi_guid guid = EFI_TCG2_PROTOCOL_GUID;
	file *tpm = NULL;
	efi_domain *domain = NULL;
	device *dev = NULL;
	uintn_t handle = 0;
	bool unregistered = false;
	int result = file_open_retry(NULL, &tpm, "/dev/tpm0", FILE_READ | FILE_WRITE);

	if (result || !tpm) {
		log_error("FAIL: TCG2 removal test cannot open actual TPM: %d", result);
		return EIO;
	}
	(void)file_close(tpm);
	dev = device_find_by_driver_id("tpm-tis-mmio");
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!dev || !domain || efi_execution_tables_create(domain)) {
		log_error("FAIL: TCG2 removal test cannot prepare TPM and domain");
		result = EIO;
		goto out;
	}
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
	if (efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS || !handle) {
		log_error("FAIL: TCG2 removal test did not discover the TPM");
		result = EIO;
		goto out;
	}
	result = device_unregister(dev);
	if (result) {
		log_error("FAIL: TCG2 prevents removal of an idle TPM: %d", result);
		goto out;
	}
	unregistered = true;
	flags = spinlock_lock_irqsave(&domain->discovery_lock);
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
	handle = 0;
	if (efi_protocol_first(domain, &guid, &handle) != EFI_NOT_FOUND || handle) {
		log_error("FAIL: TCG2 remains published after TPM removal");
		result = EIO;
		goto out;
	}
	log_info("EFI TCG2 removal self test done: 2 passed, 0 failed");
out:
	if (domain) {
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (dev && !unregistered && dev->unregistering)
		(void)device_unregister(dev);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_removal, "efi-tcg2-removal", "EFI TCG2 TPM removal",
			 tcg2_removal_selftest, SELFTEST_EXPLICIT);

#endif
