#define TAG "efi-tcg2-access-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/tcg2.h>
#include <errno.h>
#include <kernel/fs/filesystem.h>
#include <kernel/task/perm.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>

/* Restore after TCG2 event history and Final Events are implemented. */
#if defined(CONFIG_EFI_TCG2_MEASURED_BOOT)

static int tcg2_access_selftest(void)
{
	const uint8_t startup[] = { 0x80, 0x01, 0, 0, 0, 12, 0, 0, 0x01, 0x44, 0, 0 };
	const uint8_t command[] = { 0x80, 0x01, 0, 0, 0, 12, 0, 0, 0x01, 0x7b, 0, 8 };
	const efi_guid guid = EFI_TCG2_PROTOCOL_GUID;
	uint8_t response[64] = {0};
	size_t written = 0, read = 0;
	uintn_t handle = 0, interface = 0, page = 0;
	file *tpm = NULL, *restricted = NULL;
	efi_domain *domain = NULL;
	task *caller = task_current();
	int result = EIO;

	if (!caller || file_open_retry(NULL, &tpm, "/dev/tpm0", FILE_READ | FILE_WRITE) ||
	    file_write(tpm, startup, sizeof(startup), &written) || written != sizeof(startup) ||
	    file_read(tpm, response, sizeof(response), &read) || read != 10 ||
	    response[0] != 0x80 || response[1] != 1 || response[2] || response[3] ||
	    response[4] || response[5] != 10 || response[6] || response[7] ||
	    response[9] || (response[8] != 0 && response[8] != 1)) {
		log_error("FAIL: TPM access test cannot initialize its real TPM");
		goto out;
	}
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain))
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
	if (efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &interface) != EFI_SUCCESS ||
	    !interface || efi_domain_allocate_owned(domain, efi_bs_data, 1,
						VM_READ | VM_WRITE, &page) != EFI_SUCCESS ||
	    mm_copy_to_user(domain->mm, page, command, sizeof(command))) {
		log_error("FAIL: TPM access test cannot prepare EFI TCG2");
		goto out;
	}
	uint64_t arguments[] = { interface, sizeof(command), page, sizeof(response), page + 128 };
	uid_t saved_euid = caller->euid;
	gid_t saved_egid = caller->egid;
	uint32_t saved_ngroups = caller->ngroups;
	uint64_t saved_capabilities = caller->cap_effective;
	caller->euid = 65534;
	caller->egid = 65534;
	caller->ngroups = 0;
	caller->cap_effective = 0;
	int permission_error = file_permission(tpm, PERM_READ | PERM_WRITE);
	int open_error = file_open(NULL, &restricted, "/dev/tpm0", FILE_READ | FILE_WRITE);
	efi_status status = efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 3, arguments);
	uint64_t banks_arguments[] = { interface, page + 256 };
	efi_status banks_status = efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 4, banks_arguments);
	uint64_t set_banks_arguments[] = { interface, 1 };
	efi_status set_banks_status = efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 5, set_banks_arguments);
	caller->euid = saved_euid;
	caller->egid = saved_egid;
	caller->ngroups = saved_ngroups;
	caller->cap_effective = saved_capabilities;
	if (restricted)
		(void)file_close(restricted);
	if (permission_error != EACCES || open_error != EACCES) {
		log_error("FAIL: TPM access fixture did not deny the restricted task: permission=%d open=%d",
			  permission_error, open_error);
		goto out;
	}
	if (status != EFI_ACCESS_DENIED) {
		log_error("FAIL: TCG2 bypasses TPM device permissions: %#zx", status);
		goto out;
	}
	if (banks_status != EFI_ACCESS_DENIED) {
		log_error("FAIL: TCG2 PCR bank query bypasses TPM device permissions: %#zx", banks_status);
		goto out;
	}
	if (set_banks_status != EFI_ACCESS_DENIED) {
		log_error("FAIL: TCG2 PCR bank selection bypasses TPM device permissions: %#zx", set_banks_status);
		goto out;
	}
	uint64_t invalid_log_arguments[] = { interface, 0x80000000U, page + 256,
		page + 264, page + 272 };
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 1, invalid_log_arguments) !=
	    EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 does not reject an unsupported event log format");
		goto out;
	}
	efi_tcg2_capability capability = { .size = sizeof(capability) };
	uint64_t capability_arguments[] = { interface, page + 512 };
	uint64_t log_arguments[] = { interface, EFI_TCG2_EVENT_LOG_FORMAT_TCG_2,
		page + 256, page + 264, page + 272 };
	if (mm_copy_to_user(domain->mm, page + 512, &capability, sizeof(capability)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 0, capability_arguments) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &capability, page + 512, sizeof(capability)) ||
	    capability.supported_event_logs ||
	    efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 1, log_arguments) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 reports an event log without established history");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 3, arguments) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, response, page + 128, sizeof(response)) ||
	    response[0] != 0x80 || response[1] != 1 || response[2] || response[3] ||
	    response[4] || response[5] < 13 || response[5] > 20 || response[6] ||
	    response[7] || response[8] || response[9] || response[10] ||
	    !response[11] || response[11] > 8 || response[5] != response[11] + 12) {
		log_error("FAIL: TCG2 denies an authorized TPM command");
		goto out;
	}
	log_info("EFI TCG2 access self test done: 6 passed, 0 failed");
	result = 0;
out:
	if (domain) {
		if (page)
			(void)efi_domain_free_owned(domain, page, 1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (tpm)
		(void)file_close(tpm);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_access, "efi-tcg2-tpm-access", "EFI TCG2 TPM access",
			 tcg2_access_selftest, SELFTEST_EXPLICIT);

#endif
