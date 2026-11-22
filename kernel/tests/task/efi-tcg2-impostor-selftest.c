#define TAG "efi-tcg2-impostor-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include <efi/protocols/tcg2.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/tests/selftest.h>
#include <sys/stat.h>

static const file_operations impostor_ops = {0};

static int tcg2_impostor_selftest(void)
{
	const efi_guid guid = EFI_TCG2_PROTOCOL_GUID;
	const dev_t number = makedev(248, 253);
	file *opened = NULL;
	efi_domain *domain = NULL;
	uintn_t handle = 0;
	int result = devfs_register("tpm0", FILE_CHAR, number, 0600, &impostor_ops, NULL);

	if (result) {
		log_error("FAIL: TCG2 impostor test cannot register fixture: %d", result);
		return result;
	}
	result = file_open(NULL, &opened, "/dev/tpm0", FILE_READ | FILE_WRITE);
	if (result || !opened || opened->ops != &impostor_ops) {
		log_error("FAIL: TCG2 impostor test cannot open fixture: %d", result);
		result = EIO;
		goto out;
	}
	(void)file_close(opened);
	opened = NULL;
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain)) {
		log_error("FAIL: TCG2 impostor test cannot create domain");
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
	if (efi_protocol_first(domain, &guid, &handle) != EFI_NOT_FOUND || handle) {
		log_error("FAIL: TCG2 publishes an unrelated device as a TPM");
		result = EIO;
	} else {
		log_info("EFI TCG2 impostor self test done: 1 passed, 0 failed");
		result = 0;
	}
out:
	if (domain) {
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (opened)
		(void)file_close(opened);
	if (devfs_unregister("tpm0", FILE_CHAR, number))
		result = EIO;
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_impostor, "efi-tcg2-impostor", "EFI TCG2 impostor device",
			 tcg2_impostor_selftest, SELFTEST_EXPLICIT);
