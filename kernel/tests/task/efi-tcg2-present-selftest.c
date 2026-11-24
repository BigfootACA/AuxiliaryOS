/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-tcg2-present-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/tcg2.h>
#include <kernel/fs/filesystem.h>
#include <kernel/tests/selftest.h>

/* Restore after TCG2 event history and Final Events are implemented. */
#if defined(CONFIG_EFI_TCG2_MEASURED_BOOT)

static int tpm_property(file *tpm, uint32_t property, uint32_t *value)
{
	uint8_t command[] = { 0x80, 0x01, 0, 0, 0, 22, 0, 0, 0x01, 0x7a,
		0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0, 1 };
	uint8_t response[64] = {0};
	size_t written = 0, read = 0;

	command[14] = property >> 24;
	command[15] = property >> 16;
	command[16] = property >> 8;
	command[17] = property;
	if (file_write(tpm, command, sizeof(command), &written) || written != sizeof(command) ||
	    file_read(tpm, response, sizeof(response), &read) || read != 27 ||
	    response[0] != 0x80 || response[1] != 1 || response[2] || response[3] ||
	    response[4] || response[5] != read || response[6] || response[7] ||
	    response[8] || response[9] || response[11] || response[12] ||
	    response[13] || response[14] != 6 || response[15] || response[16] ||
	    response[17] || response[18] != 1 || response[19] != command[14] ||
	    response[20] != command[15] || response[21] != command[16] ||
	    response[22] != command[17])
		return EIO;
	*value = ((uint32_t)response[23] << 24) | ((uint32_t)response[24] << 16) |
		((uint32_t)response[25] << 8) | response[26];
	return 0;
}

static int tpm_pcr_banks(file *tpm, uint32_t *supported, uint32_t *active)
{
	const uint8_t command[] = { 0x80, 0x01, 0, 0, 0, 22, 0, 0, 0x01, 0x7a,
		0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0, 1 };
	uint8_t response[512] = {0};
	size_t written = 0, read = 0;

	*supported = *active = 0;
	if (file_write(tpm, command, sizeof(command), &written) || written != sizeof(command) ||
	    file_read(tpm, response, sizeof(response), &read) || read < 19 ||
	    response[0] != 0x80 || response[1] != 1 || response[2] || response[3] ||
	    (((size_t)response[4] << 8) | response[5]) != read || response[6] ||
	    response[7] || response[8] || response[9] || response[11] || response[12] ||
	    response[13] || response[14] != 5 || response[15] || response[16] ||
	    response[17] || response[18] > 16)
		return EIO;
	size_t offset = 19;
	for (unsigned index = 0; index < response[18]; index++) {
		if (offset + 3 > read || response[offset + 2] > read - offset - 3)
			return EIO;
		unsigned length = response[offset + 2];
		uint32_t bit = 0;
		if (response[offset] == 0) {
			switch (response[offset + 1]) {
			case 0x04: bit = 1; break;
			case 0x0b: bit = 2; break;
			case 0x0c: bit = 4; break;
			case 0x0d: bit = 8; break;
			case 0x12: bit = 16; break;
			}
		}
		if (bit) {
			*supported |= bit;
			for (unsigned byte = 0; byte < length; byte++)
				if (response[offset + 3 + byte])
					*active |= bit;
		}
		offset += 3 + length;
	}
	return offset == read ? 0 : EIO;
}

static int tcg2_present_selftest(void)
{
	const uint8_t command[] = { 0x80, 0x01, 0, 0, 0, 12, 0, 0, 0x01, 0x7b, 0, 8 };
	const uint8_t startup[] = { 0x80, 0x01, 0, 0, 0, 12, 0, 0, 0x01, 0x44, 0, 0 };
	const efi_guid protocol = EFI_TCG2_PROTOCOL_GUID;
	uint8_t response[64] = {0};
	size_t written = 0, read = 0;
	uintn_t handle = 0, interface = 0, page = 0;
	file *tpm = NULL;
	efi_domain *domain = NULL;
	int result = EIO;

	int open_error = file_open_retry(NULL, &tpm, "/dev/tpm0", FILE_READ | FILE_WRITE);
	int write_error = open_error ? 0 : file_write(tpm, startup, sizeof(startup), &written);
	int read_error = open_error || write_error ? 0 : file_read(tpm, response, sizeof(response), &read);
	if (open_error || write_error || read_error || written != sizeof(startup) || read != 10 ||
	    response[0] != 0x80 || response[1] != 0x01 || response[2] || response[3] ||
	    response[4] || response[5] != 10 || response[6] || response[7] ||
	    response[9] || (response[8] != 0 && response[8] != 1)) {
		log_error("FAIL: TPM2_Startup: open=%d write=%d read=%d written=%zu read=%zu status=%02x%02x%02x%02x",
			  open_error, write_error, read_error, written, read,
			  response[6], response[7], response[8], response[9]);
		goto out;
	}
	memset(response, 0, sizeof(response));
	written = read = 0;
	write_error = file_write(tpm, command, sizeof(command), &written);
	read_error = write_error ? 0 : file_read(tpm, response, sizeof(response), &read);
	if (open_error || write_error || read_error || written != sizeof(command) || read < 12 ||
	    response[0] != 0x80 || response[1] != 0x01 || response[6] || response[7] ||
	    response[8] || response[9] || response[2] || response[3] || response[4] ||
	    response[5] != read || response[10] || !response[11] || response[11] > 8 ||
	    read != (size_t)response[11] + 12) {
		log_error("FAIL: TPM test device did not answer TPM2_GetRandom: open=%d write=%d read=%d written=%zu read=%zu status=%02x%02x%02x%02x",
			  open_error, write_error, read_error, written, read,
			  response[6], response[7], response[8], response[9]);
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
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS ||
	    !interface) {
		log_error("FAIL: active TPM does not provide EFI TCG2 protocol");
		goto out;
	}
	if (efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE, &page) != EFI_SUCCESS)
		goto out;
	efi_tcg2_capability capability = { .size = 1 };
	uint64_t capability_args[] = { interface, page };
	if (mm_copy_to_user(domain->mm, page, &capability, sizeof(capability)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 0, capability_args) != EFI_BUFFER_TOO_SMALL ||
	    mm_copy_from_user(domain->mm, &capability, page, sizeof(capability)) ||
	    capability.size != sizeof(capability)) {
		log_error("FAIL: TCG2 capability size negotiation");
		goto out;
	}
	memset(&capability, 0xa5, sizeof(capability));
	capability.size = offsetof(efi_tcg2_capability, number_of_pcr_banks);
	if (mm_copy_to_user(domain->mm, page, &capability, sizeof(capability)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 0, capability_args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &capability, page, sizeof(capability)) ||
	    capability.size != offsetof(efi_tcg2_capability, number_of_pcr_banks) ||
	    capability.structure_version.major != 1 || capability.structure_version.minor != 0 ||
	    capability.protocol_version.major != 1 || capability.protocol_version.minor != 0 ||
	    capability.number_of_pcr_banks != UINT32_C(0xa5a5a5a5) ||
	    capability.active_pcr_banks != UINT32_C(0xa5a5a5a5)) {
		log_error("FAIL: TrEE 1.0 capability compatibility");
		goto out;
	}
	memset(&capability, 0, sizeof(capability));
	capability.size = sizeof(capability);
	if (mm_copy_to_user(domain->mm, page, &capability, sizeof(capability)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 0, capability_args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &capability, page, sizeof(capability)) ||
	    !capability.tpm_present || capability.max_command_size < sizeof(command) ||
	    capability.max_response_size < sizeof(response) || !capability.active_pcr_banks ||
	    (capability.active_pcr_banks & ~capability.hash_algorithm_bitmap)) {
		log_error("FAIL: TCG2 capability does not reflect the active TPM");
		goto out;
	}
	uint32_t manufacturer = 0, max_command = 0, max_response = 0;
	uint32_t supported = 0, active = 0;
	if (tpm_property(tpm, 0x105, &manufacturer) ||
	    tpm_property(tpm, 0x11e, &max_command) ||
	    tpm_property(tpm, 0x11f, &max_response) ||
	    tpm_pcr_banks(tpm, &supported, &active) ||
	    capability.manufacturer_id != manufacturer ||
	    capability.max_command_size != MIN(max_command, 4096U) ||
	    capability.max_response_size != MIN(max_response, 4096U) ||
	    !capability.hash_algorithm_bitmap ||
	    (capability.hash_algorithm_bitmap & ~supported) ||
	    capability.active_pcr_banks != (active & capability.hash_algorithm_bitmap) ||
	    capability.number_of_pcr_banks !=
		    (unsigned)__builtin_popcount(capability.hash_algorithm_bitmap) ||
	    capability.structure_version.major != 1 || capability.structure_version.minor != 1 ||
	    capability.protocol_version.major != 1 || capability.protocol_version.minor != 1) {
		log_error("FAIL: TCG2 capability differs from TPM properties");
		goto out;
	}
	uint32_t active_result = 0;
	uint64_t active_args[] = { interface, page + 512 };
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 4, active_args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &active_result, page + 512, sizeof(active_result)) ||
	    active_result != (active & capability.hash_algorithm_bitmap)) {
		log_error("FAIL: TCG2 active PCR banks differ from the real TPM");
		goto out;
	}
	active_args[1] = 0;
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 4, active_args) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 active PCR banks accepts a null output");
		goto out;
	}
	uint64_t set_banks_args[] = { interface, 0 };
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 5, set_banks_args) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 accepts an empty PCR bank selection");
		goto out;
	}
	set_banks_args[1] = ~capability.hash_algorithm_bitmap;
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 5, set_banks_args) != EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 accepts unsupported PCR banks");
		goto out;
	}
	set_banks_args[1] = active_result;
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 5, set_banks_args) != EFI_UNSUPPORTED) {
		log_error("FAIL: TCG2 reports PCR bank selection without physical presence support");
		goto out;
	}
	uint64_t command_args[] = { interface, sizeof(command), page + 128, sizeof(response), page + 256 };
	if (mm_copy_to_user(domain->mm, page + 128, command, sizeof(command)))
		goto out;
	command_args[3] = 10;
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 3, command_args) != EFI_BUFFER_TOO_SMALL) {
		log_error("FAIL: TCG2 SubmitCommand accepts a truncated TPM response");
		goto out;
	}
	command_args[3] = sizeof(response);
	memset(response, 0, sizeof(response));
	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 3, command_args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, response, page + 256, sizeof(response)) ||
	    response[0] != 0x80 || response[1] != 0x01 || response[2] || response[3] ||
	    response[4] || response[5] < 13 || response[5] > 20 || response[6] || response[7] ||
	    response[8] || response[9] || response[10] || !response[11] || response[11] > 8 ||
	    response[5] != (uint8_t)(response[11] + 12)) {
		log_error("FAIL: TCG2 SubmitCommand cannot use the real TPM");
		goto out;
	}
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

REGISTER_DRIVER_SELFTEST(efi_tcg2_present, "efi-tcg2-tpm-present", "EFI TCG2 present TPM",
			 tcg2_present_selftest, SELFTEST_EXPLICIT);

#endif
