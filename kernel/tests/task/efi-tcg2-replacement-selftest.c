#define TAG "efi-tcg2-replacement-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/tcg2.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/tests/selftest.h>

/* Restore after TCG2 event history and Final Events are implemented. */
#if defined(CONFIG_EFI_TCG2_MEASURED_BOOT)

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

static int tcg2_replacement_selftest(void)
{
	const efi_guid guid = EFI_TCG2_PROTOCOL_GUID;
	file *tpm = NULL;
	device *dev = NULL, *parent = NULL;
	efi_domain *domain = NULL;
	uintn_t handle = 0, old_interface = 0, new_interface = 0;
	bool removed = false;
	int result = file_open_retry(NULL, &tpm, "/dev/tpm0", FILE_READ | FILE_WRITE);

	if (result || !tpm) {
		log_error("FAIL: TCG2 replacement test cannot open actual TPM: %d", result);
		return EIO;
	}
	(void)file_close(tpm);
	dev = device_find_by_driver_id("tpm-tis-mmio");
	if (dev)
		parent = dev->parent;
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!dev || !parent || !domain || efi_execution_tables_create(domain)) {
		log_error("FAIL: TCG2 replacement test cannot prepare TPM and domain");
		result = EIO;
		goto out;
	}
	wait_discovery(domain);
	if (efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &old_interface) != EFI_SUCCESS ||
	    !old_interface || device_unregister(dev)) {
		log_error("FAIL: TCG2 replacement test cannot remove original TPM");
		result = EIO;
		goto out;
	}
	removed = true;
	wait_discovery(domain);
	handle = 0;
	if (efi_protocol_first(domain, &guid, &handle) != EFI_NOT_FOUND || handle ||
	    device_register(parent, dev) || driver_call_probe(dev)) {
		log_error("FAIL: TCG2 replacement test cannot reprobe the TPM");
		result = EIO;
		goto out;
	}
	removed = false;
	wait_discovery(domain);
	if (efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &new_interface) != EFI_SUCCESS ||
	    !new_interface) {
		log_error("FAIL: TCG2 replacement test cannot discover replacement TPM");
		result = EIO;
		goto out;
	}
	if (old_interface == new_interface) {
		log_error("FAIL: TCG2 reuses a stale protocol for a replacement TPM");
		result = EIO;
		goto out;
	}
	uint64_t stale_arguments[] = { old_interface, 0 };
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 0, stale_arguments) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 accepts a stale protocol after TPM replacement");
		result = EIO;
		goto out;
	}
	log_info("EFI TCG2 replacement self test done: 2 passed, 0 failed");
	result = 0;
out:
	if (domain) {
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (removed && dev && dev->unregistering)
		(void)device_unregister(dev);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_replacement, "efi-tcg2-replacement",
			 "EFI TCG2 TPM replacement", tcg2_replacement_selftest, SELFTEST_EXPLICIT);

#endif
