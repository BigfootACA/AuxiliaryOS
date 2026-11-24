#define TAG "efi-tcg2-event-log-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/tcg2.h>
#include <kernel/crypt/hash.h>
#include <kernel/fs/filesystem.h>
#include <kernel/tests/selftest.h>

/* Restore after TCG2 event history and Final Events are implemented. */
#if defined(CONFIG_EFI_TCG2_MEASURED_BOOT)

static int read_sha256_pcr10(file *tpm, uint8_t *digest)
{
	const uint8_t command[] = { 0x80, 0x01, 0, 0, 0, 20, 0, 0, 0x01, 0x7e,
		0, 0, 0, 1, 0, 0x0b, 3, 0, 4, 0 };
	uint8_t response[128] = {0};
	size_t written = 0, read = 0;

	if (file_write(tpm, command, sizeof(command), &written) || written != sizeof(command) ||
	    file_read(tpm, response, sizeof(response), &read) || read != 62 ||
	    response[0] != 0x80 || response[1] != 1 || response[2] || response[3] ||
	    response[4] || response[5] != read || response[6] || response[7] ||
	    response[8] || response[9] || response[14] || response[15] ||
	    response[16] || response[17] != 1 || response[18] || response[19] != 0x0b ||
	    response[20] != 3 || response[21] || response[22] != 4 || response[23] ||
	    response[24] || response[25] || response[26] || response[27] != 1 ||
	    response[28] || response[29] != CRYPTO_SHA256_DIGEST_SIZE)
		return EIO;
	memcpy(digest, response + 30, CRYPTO_SHA256_DIGEST_SIZE);
	return 0;
}

static int sha256_pair(const void *first, size_t first_size, const void *second,
		       size_t second_size, uint8_t *digest)
{
	crypto_hash *hash = crypto_hash_create(CRYPTO_ALGORITHM_SHA256);

	if (!hash)
		return ENOMEM;
	int error = crypto_hash_update(hash, first, first_size) ||
		(second_size && crypto_hash_update(hash, second, second_size)) ||
		crypto_hash_final(hash, digest, CRYPTO_SHA256_DIGEST_SIZE);
	crypto_hash_free(hash);
	return error ? EIO : 0;
}

static uint32_t read_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
		(uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static bool valid_final_event(const uint8_t *buffer, size_t size, const uint8_t *digest,
			      const uint8_t *description, size_t description_size)
{
	if (size < 12 || read_le32(buffer) != 10 || read_le32(buffer + 4) != 5)
		return false;
	uint32_t count = read_le32(buffer + 8);
	size_t offset = 12;
	bool found = false;

	if (!count || count > 4)
		return false;
	for (uint32_t index = 0; index < count; index++) {
		if (offset > size - 2)
			return false;
		uint16_t algorithm = buffer[offset] | (uint16_t)buffer[offset + 1] << 8;

		offset += 2;
		size_t length;

		switch (algorithm) {
		case 0x0004:
			length = 20;
			break;
		case 0x000b:
			length = 32;
			break;
		case 0x000c:
			length = 48;
			break;
		case 0x000d:
			length = 64;
			break;
		default:
			return false;
		}
		if (length > size - offset)
			return false;
		if (algorithm == 0x000b) {
			if (found || memcmp(buffer + offset, digest, length))
				return false;
			found = true;
		}
		offset += length;
	}
	return found && offset <= size - 4 && read_le32(buffer + offset) == description_size &&
		description_size <= size - offset - 4 &&
		!memcmp(buffer + offset + 4, description, description_size);
}

static int tcg2_event_log_selftest(void)
{
	const uint8_t startup[] = { 0x80, 0x01, 0, 0, 0, 12, 0, 0, 0x01, 0x44, 0, 0 };
	const efi_guid protocol = EFI_TCG2_PROTOCOL_GUID;
	const efi_guid final_guid = EFI_TCG2_FINAL_EVENTS_TABLE_GUID;
	uint8_t response[64] = {0};
	size_t written = 0, read = 0;
	efi_domain *domain = NULL;
	file *tpm = NULL;
	uintn_t handle = 0, interface = 0, page = 0;
	int result = EIO;

	if (file_open(NULL, &tpm, "/dev/tpm0", FILE_READ | FILE_WRITE)) {
		log_error("FAIL: event log test requires an actual TPM");
		return EIO;
	}
	int write_status = file_write(tpm, startup, sizeof(startup), &written);
	int read_status = write_status ? 0 : file_read(tpm, response, sizeof(response), &read);
	if (write_status || read_status || written != sizeof(startup) || read != 10 ||
	    response[0] != 0x80 || response[1] != 1 || response[2] || response[3] ||
	    response[4] || response[5] != 10 || response[6] || response[7] ||
	    response[9] || (response[8] != 0 && response[8] != 1)) {
		log_error("FAIL: event log test cannot initialize TPM: %d %d %zu %zu %#x",
			  write_status, read_status, written, read, response[8]);
		goto out;
	}
	domain = efi_domain_create(12, EFI_EXECUTION_EL0);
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
	    !interface || efi_domain_allocate_owned(domain, efi_bs_data, 1,
						VM_READ | VM_WRITE, &page) != EFI_SUCCESS) {
		log_error("FAIL: event log test cannot locate TCG2");
		goto out;
	}
	efi_tcg2_capability capability = { .size = sizeof(capability) };
	uint64_t capability_args[] = { interface, page };
	int write_error = mm_copy_to_user(domain->mm, page, &capability, sizeof(capability));
	efi_status query = write_error ? EFI_INVALID_PARAMETER :
		efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 0, capability_args);
	int read_error = query == EFI_SUCCESS ?
		mm_copy_from_user(domain->mm, &capability, page, sizeof(capability)) : 0;

	if (write_error || query != EFI_SUCCESS || read_error) {
		log_error("FAIL: event log test cannot query TPM capability: %d %#llx %d",
			  write_error, (unsigned long long)query, read_error);
		goto out;
	}
	if (!(capability.supported_event_logs & EFI_TCG2_EVENT_LOG_FORMAT_TCG_2)) {
		log_error("FAIL: real TPM TCG2 does not provide a TCG2 event log");
		goto out;
	}
	uint64_t invalid_log_args[] = { interface, 0x80000000U, 0, 0, 0 };

	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 1, invalid_log_args) !=
	    EFI_INVALID_PARAMETER) {
		log_error("FAIL: TCG2 accepts an invalid event log format");
		goto out;
	}
	uint64_t log_args[] = { interface, EFI_TCG2_EVENT_LOG_FORMAT_TCG_2,
		page + 128, page + 136, page + 144 };
	uint64_t location = 0, last = 0;
	bool truncated = true;

	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 1, log_args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &location, page + 128, sizeof(location)) ||
	    mm_copy_from_user(domain->mm, &last, page + 136, sizeof(last)) ||
	    mm_copy_from_user(domain->mm, &truncated, page + 144, sizeof(truncated)) ||
	    !location || last < location || truncated) {
		log_error("FAIL: TCG2 event log location or state is invalid");
		goto out;
	}
	uint8_t header[48];

	if (mm_copy_from_user(domain->mm, header, location, sizeof(header)) ||
	    memcmp(header + 32, "Spec ID Event03", sizeof("Spec ID Event03"))) {
		log_error("FAIL: TCG2 event log is missing the Spec ID header");
		goto out;
	}
	uintn_t final_address = 0;

	mutex_lock_uninterruptible(&domain->lock);
	for (size_t index = 0; index < domain->configuration_count; index++)
		if (!memcmp(&domain->configuration_guids[index], &final_guid, sizeof(final_guid)))
			final_address = domain->configuration_addresses[index];
	mutex_unlock(&domain->lock);
	efi_tcg2_final_events final;

	if (!final_address || mm_copy_from_user(domain->mm, &final, final_address, sizeof(final)) ||
	    final.version != EFI_TCG2_FINAL_EVENTS_VERSION || final.number_of_events) {
		log_error("FAIL: TCG2 final events table is missing or invalid");
		goto out;
	}
	const uint8_t measured[] = "TCG2 measured data";
	const uint8_t description[] = "TCG2 test event";
	struct {
		uint32_t size;
		efi_tcg2_event_header header;
		uint8_t description[sizeof(description)];
	} cdecl_attr_packed event = {
		.size = sizeof(event),
		.header = { sizeof(efi_tcg2_event_header), 1, 10, 5 },
	};
	memcpy(event.description, description, sizeof(description));
	uint8_t old_pcr[CRYPTO_SHA256_DIGEST_SIZE], data_hash[CRYPTO_SHA256_DIGEST_SIZE];
	uint8_t expected[CRYPTO_SHA256_DIGEST_SIZE], actual[CRYPTO_SHA256_DIGEST_SIZE];

	if (!(capability.active_pcr_banks & 2) || read_sha256_pcr10(tpm, old_pcr) ||
	    sha256_pair(measured, sizeof(measured), NULL, 0, data_hash) ||
	    sha256_pair(old_pcr, sizeof(old_pcr), data_hash, sizeof(data_hash), expected) ||
	    mm_copy_to_user(domain->mm, page + 256, measured, sizeof(measured)) ||
	    mm_copy_to_user(domain->mm, page + 512, &event, sizeof(event))) {
		log_error("FAIL: event log test cannot prepare a real PCR measurement");
		goto out;
	}
	uint64_t extend_args[] = { interface, 0, page + 256, sizeof(measured), page + 512 };

	if (efi_provider_invoke(domain, EFI_PROVIDER_TCG2, 2, extend_args) != EFI_SUCCESS ||
	    read_sha256_pcr10(tpm, actual) || memcmp(actual, expected, sizeof(actual))) {
		log_error("FAIL: TCG2 did not extend the real SHA256 PCR");
		goto out;
	}
	if (mm_copy_from_user(domain->mm, &final, final_address, sizeof(final)) ||
	    final.number_of_events != 1) {
		log_error("FAIL: TCG2 did not record a final event after GetEventLog");
		goto out;
	}
	uint8_t final_event[256];

	if (mm_copy_from_user(domain->mm, final_event, final_address + sizeof(final),
			      sizeof(final_event)) ||
	    !valid_final_event(final_event, sizeof(final_event), data_hash,
			       description, sizeof(description))) {
		log_error("FAIL: TCG2 final event contents do not match the measurement");
		goto out;
	}
	log_info("EFI TCG2 event log self test done: 2 passed, 0 failed");
	result = 0;
out:
	if (domain) {
		if (page)
			(void)efi_domain_free_owned(domain, page, 1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	(void)file_close(tpm);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_tcg2_event_log, "efi-tcg2-event-log",
			 "EFI TCG2 event log", tcg2_event_log_selftest, SELFTEST_EXPLICIT);

#endif
