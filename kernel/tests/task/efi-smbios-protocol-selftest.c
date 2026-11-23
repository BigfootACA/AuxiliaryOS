/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-smbios-protocol-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/call-private.h"
#include "../../uefi/providers/discovery.h"
#include <efi/guids/memory_attributes.h>
#include <efi/protocols/smbios.h>
#include <kernel/firmware/smbios.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>

typedef struct configuration_race {
	efi_domain *domain;
	const efi_guid *guids;
	uintn_t page;
	bool ready;
	bool stop;
	unsigned reads;
} configuration_race;

static int configuration_reader(void *argument)
{
	configuration_race *race = argument;
	efi_execution_tables *tables = (void *)mm_phys_to_virt(race->domain->tables);
	__atomic_store_n(&race->ready, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&race->stop, __ATOMIC_ACQUIRE)) {
		efi_configuration_table entries[EFI_CONFIGURATION_CAPACITY];
		uintn_t address = (uintn_t)__atomic_load_n(&tables->system.cfg_table,
								__ATOMIC_ACQUIRE);
		size_t count = tables->system.entries;
		uintn_t values[2] = { 0, 0 };
		if (count > ARRAY_SIZE(entries) ||
		    mm_copy_from_user(race->domain->mm, entries, address,
				      count * sizeof(entries[0])))
			return EIO;
		for (size_t index = 0; index < count; index++)
			for (size_t item = 0; item < 2; item++)
				if (!memcmp(&entries[index].guid, &race->guids[item],
					    sizeof(race->guids[item])))
					values[item] = (uintn_t)entries[index].table;
		if (!((values[0] == race->page + 32 && values[1] == race->page + 48) ||
		      (values[0] == race->page + 64 && values[1] == race->page + 80)))
			return EIO;
		__atomic_add_fetch(&race->reads, 1, __ATOMIC_RELEASE);
		task_yield();
	}
	return 0;
}

static int configuration_race_test(efi_domain *domain, const efi_guid *guids,
				   uintn_t page)
{
	configuration_race race = { .domain = domain, .guids = guids, .page = page };
	task *reader = task_create_kernel_ex("efi-config-reader", configuration_reader,
					     &race, TASK_PRIORITY_DEFAULT, false);
	if (!reader)
		return ENOMEM;
	if (task_start(reader)) {
		task_free(reader);
		return EIO;
	}
	while (!__atomic_load_n(&race.ready, __ATOMIC_ACQUIRE))
		task_yield();
	uintn_t expected[2] = { page + 32, page + 48 };
	int result = 0, reader_result = -1;
	for (unsigned index = 0; index < 32; index++) {
		uintn_t addresses[2] = {
			page + (index % 2 ? 32 : 64),
			page + (index % 2 ? 48 : 80),
		};
		if (efi_configuration_replace_many(domain, guids, expected, addresses, 2) !=
		    EFI_SUCCESS) {
			result = EIO;
			break;
		}
		expected[0] = addresses[0];
		expected[1] = addresses[1];
		task_yield();
	}
	__atomic_store_n(&race.stop, true, __ATOMIC_RELEASE);
	if (task_join(reader, &reader_result) || reader_result ||
	    !__atomic_load_n(&race.reads, __ATOMIC_ACQUIRE))
		result = EIO;
	return result;
}

static uintn_t config_address(efi_domain *domain, const efi_guid *guid)
{
	uintn_t result = 0;

	mutex_lock_uninterruptible(&domain->lock);
	for (size_t index = 0; index < domain->configuration_count; index++) {
		if (!memcmp(&domain->configuration_guids[index], guid, sizeof(*guid))) {
			result = domain->configuration_addresses[index];
			break;
		}
	}
	mutex_unlock(&domain->lock);
	return result;
}

static int first_record_matches_config(efi_domain *domain,
				       const efi_smbios_table_header *record)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	efi_smbios_table_header first;
	uintn_t entry_address = config_address(domain, &guid3);
	uintn_t record_address;

	if (entry_address) {
		smbios3_entry entry;
		if (mm_copy_from_user(domain->mm, &entry, entry_address, sizeof(entry)))
			return EFAULT;
		record_address = entry.address;
	} else {
		smbios2_entry entry;
		entry_address = config_address(domain, &guid2);
		if (!entry_address ||
		    mm_copy_from_user(domain->mm, &entry, entry_address, sizeof(entry)))
			return EFAULT;
		record_address = entry.address;
	}
	if (mm_copy_from_user(domain->mm, &first, record_address, sizeof(first)))
		return EFAULT;
	if (memcmp(&first, record, sizeof(first))) {
		log_error("FAIL: SMBIOS initial record disagrees with configuration table");
		return EIO;
	}
	return 0;
}

static int configuration_pair_test(efi_domain *domain)
{
	const efi_guid guids[] = {
		{ 0xd0808ed1, 0x84d1, 0x4a3f, { 0xad, 0x83, 0x33, 0xa9, 0xee, 0x11, 0x01, 0x01 } },
		{ 0xd0808ed2, 0x84d1, 0x4a3f, { 0xad, 0x83, 0x33, 0xa9, 0xee, 0x11, 0x01, 0x01 } },
	};
	uintn_t page = 0, addresses[2], expected[2];
	efi_status status;
	int result = EIO;

	status = efi_domain_allocate_owned(domain, efi_bs_data, 1,
					   VM_READ | VM_WRITE, &page);
	if (status != EFI_SUCCESS)
		return ENOMEM;
	if (efi_configuration_install(domain, &guids[0], page) != EFI_SUCCESS ||
	    efi_configuration_install(domain, &guids[1], page + 16) != EFI_SUCCESS)
		goto out;
	efi_execution_tables *tables = (void *)mm_phys_to_virt(domain->tables);
	efi_system_table before = tables->system;
	efi_configuration_table old_entries[EFI_CONFIGURATION_CAPACITY];
	if (before.entries > ARRAY_SIZE(old_entries) ||
	    mm_copy_from_user(domain->mm, old_entries, (uintn_t)before.cfg_table,
			      before.entries * sizeof(old_entries[0])))
		goto out;
	addresses[0] = page + 32;
	addresses[1] = UINTN_MAX;
	expected[0] = page;
	expected[1] = page + 16;
	if (efi_configuration_replace_many(domain, guids, expected, addresses, 2) != EFI_INVALID_PARAMETER ||
	    config_address(domain, &guids[0]) != page ||
	    config_address(domain, &guids[1]) != page + 16)
		goto out;
	addresses[1] = page + 48;
	expected[1] = page + 24;
	if (efi_configuration_replace_many(domain, guids, expected, addresses, 2) != EFI_ABORTED ||
	    config_address(domain, &guids[0]) != page ||
	    config_address(domain, &guids[1]) != page + 16)
		goto out;
	expected[1] = page + 16;
	if (efi_configuration_replace_many(domain, guids, expected, addresses, 2) != EFI_SUCCESS ||
	    config_address(domain, &guids[0]) != addresses[0] ||
	    config_address(domain, &guids[1]) != addresses[1])
		goto out;
	efi_system_table system = tables->system;
	efi_configuration_table entries[EFI_CONFIGURATION_CAPACITY];
	bool found[2] = { false, false };
	uint32_t stored_crc = system.header.crc32;
	if (system.cfg_table == before.cfg_table ||
	    mm_copy_from_user(domain->mm, entries, (uintn_t)before.cfg_table,
			      before.entries * sizeof(entries[0])) ||
	    memcmp(entries, old_entries, before.entries * sizeof(entries[0])))
		goto out;
	if (system.entries > ARRAY_SIZE(entries) ||
	    mm_copy_from_user(domain->mm, entries, (uintn_t)system.cfg_table,
			      system.entries * sizeof(entries[0])))
		goto out;
	for (size_t index = 0; index < system.entries; index++)
		for (size_t item = 0; item < ARRAY_SIZE(guids); item++)
			if (!memcmp(&entries[index].guid, &guids[item], sizeof(guids[item])) &&
			    (uintn_t)entries[index].table == addresses[item])
				found[item] = true;
	if (!found[0] || !found[1])
		goto out;
	system.header.crc32 = 0;
	if (crc32(&system, sizeof(system)) != stored_crc)
		goto out;
	if (configuration_race_test(domain, guids, page))
		goto out;
	if (efi_configuration_install(domain, &guids[0], page + 96) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, entries, (uintn_t)before.cfg_table,
			      before.entries * sizeof(entries[0])) ||
	    memcmp(entries, old_entries, before.entries * sizeof(entries[0]))) {
		log_error("FAIL: generic configuration update overwrites a retained view");
		goto out;
	}
	result = 0;
out:
	(void)efi_configuration_install(domain, &guids[0], 0);
	(void)efi_configuration_install(domain, &guids[1], 0);
	(void)efi_domain_free_owned(domain, page, 1);
	if (result)
		log_error("FAIL: configuration pair replacement or rollback");
	return result;
}

static int configuration_exhaustion_test(efi_domain *domain)
{
	const efi_guid guids[] = {
		{ 0xd0808ed3, 0x84d1, 0x4a3f, { 0xad, 0x83, 0x33, 0xa9, 0xee, 0x11, 0x01, 0x01 } },
		{ 0xd0808ed4, 0x84d1, 0x4a3f, { 0xad, 0x83, 0x33, 0xa9, 0xee, 0x11, 0x01, 0x01 } },
	};
	uintn_t page = 0;
	int result = EIO;

	if (efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
				      &page) != EFI_SUCCESS)
		return ENOMEM;
	if (efi_configuration_install(domain, &guids[0], page) != EFI_SUCCESS ||
	    efi_configuration_install(domain, &guids[1], page + 16) != EFI_SUCCESS)
		goto out;
	uintn_t expected[] = { page, page + 16 };
	efi_execution_tables *tables = (void *)mm_phys_to_virt(domain->tables);
	for (unsigned attempt = 0; attempt < 128; attempt++) {
		uintn_t addresses[] = { page + (attempt % 2 ? 0 : 32),
				       page + (attempt % 2 ? 16 : 48) };
		efi_system_table before = tables->system;
		efi_status status = efi_configuration_replace_many(domain, guids, expected,
								    addresses, ARRAY_SIZE(guids));
		if (status == EFI_OUT_OF_RESOURCES) {
			if (attempt && config_address(domain, &guids[0]) == expected[0] &&
			    config_address(domain, &guids[1]) == expected[1] &&
			    !memcmp(&before, &tables->system, sizeof(before))) {
				uintn_t view = domain->configuration_view;
				size_t view_count = domain->configuration_view_count;
				if (efi_configuration_install(domain, &guids[0], page + 96) == EFI_SUCCESS &&
				    config_address(domain, &guids[0]) == page + 96 &&
				    config_address(domain, &guids[1]) == expected[1] &&
				    domain->configuration_view == view &&
				    domain->configuration_view_count == view_count &&
				    !memcmp(&before, &tables->system, sizeof(before))) {
					if (efi_configuration_install(domain, &guids[0], 0) != EFI_SUCCESS ||
					    config_address(domain, &guids[0]) ||
					    config_address(domain, &guids[1]) != expected[1] ||
					    domain->configuration_view != view ||
					    domain->configuration_view_count != view_count) {
						log_error("FAIL: single table removal reallocates its configuration view");
						result = EIO;
					}else {
						result = 0;
					}
				}else {
					log_error("FAIL: InstallConfigurationTable is blocked by the SMBIOS view budget");
				}
			}
			break;
		}
		if (status != EFI_SUCCESS)
			break;
		expected[0] = addresses[0];
		expected[1] = addresses[1];
	}
out:
	(void)efi_configuration_install(domain, &guids[0], 0);
	(void)efi_configuration_install(domain, &guids[1], 0);
	(void)efi_domain_free_owned(domain, page, 1);
	if (result)
		log_error("FAIL: configuration exhaustion does not preserve published state");
	return result;
}

static int enumeration_test(efi_domain *domain, uintn_t interface,
			    uintn_t buffer)
{
	efi_smbios_handle current = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_smbios_table_header record;
	uintn_t address;
	uint64_t args[8] = { interface, buffer, 0, buffer + 16, 0 };
	if (mm_copy_to_user(domain->mm, buffer, &current, sizeof(current)))
		return EFAULT;
	for (unsigned count = 0; count < 65536; count++) {
		efi_status status = efi_provider_invoke(
			domain, EFI_PROVIDER_SMBIOS, 3, args);
		if (mm_copy_from_user(domain->mm, &current, buffer,
				      sizeof(current)))
			return EFAULT;
		if (status == EFI_NOT_FOUND) {
			if (current == EFI_SMBIOS_HANDLE_PI_RESERVED) {
				log_info(
					"SMBIOS enumeration boundary checks passed");
				return 0;
			}
			log_error(
				"FAIL: SMBIOS enumeration does not reset the exhausted handle");
			return EIO;
		}
		if (status != EFI_SUCCESS ||
		    mm_copy_from_user(domain->mm, &address, buffer + 16,
				      sizeof(address)) ||
		    mm_copy_from_user(domain->mm, &record, address,
				      sizeof(record)))
			return EIO;
		if (record.type == 127) {
			log_error(
				"FAIL: SMBIOS enumeration exposes the end-of-table marker");
			return EIO;
		}
	}
	log_error("FAIL: SMBIOS enumeration did not terminate");
	return EIO;
}

static int absent_record_test(efi_domain *domain, uintn_t interface,
			      uintn_t buffer)
{
	efi_smbios_handle current = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_smbios_type type = 127;
	uint64_t args[8] = { interface, buffer, buffer + 8, buffer + 16, 0 };
	if (mm_copy_to_user(domain->mm, buffer, &current, sizeof(current)) ||
	    mm_copy_to_user(domain->mm, buffer + 8, &type, sizeof(type)))
		return EFAULT;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 3, args) !=
		    EFI_NOT_FOUND ||
	    mm_copy_from_user(domain->mm, &current, buffer, sizeof(current)) ||
	    current != EFI_SMBIOS_HANDLE_PI_RESERVED)
		return EIO;
	current = 0xffff;
	args[2] = 0;
	if (mm_copy_to_user(domain->mm, buffer, &current, sizeof(current)))
		return EFAULT;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 3, args) !=
		    EFI_NOT_FOUND ||
	    mm_copy_from_user(domain->mm, &current, buffer, sizeof(current)) ||
	    current != EFI_SMBIOS_HANDLE_PI_RESERVED)
		return EIO;
	return 0;
}

static int find_mutated_record(efi_domain *domain, uintn_t interface,
			       uintn_t buffer, efi_smbios_handle target,
			       const char *expected)
{
	efi_smbios_handle current = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_smbios_type type = 0x80;
	uintn_t address, producer;
	uint64_t args[8] = { interface, buffer + 192, buffer + 200,
			     buffer + 208, buffer + 216 };
	if (mm_copy_to_user(domain->mm, buffer + 192, &current,
			    sizeof(current)) ||
	    mm_copy_to_user(domain->mm, buffer + 200, &type, sizeof(type)))
		return EFAULT;
	for (unsigned count = 0; count < 65536; count++) {
		efi_status status = efi_provider_invoke(
			domain, EFI_PROVIDER_SMBIOS, 3, args);
		if (status == EFI_NOT_FOUND)
			return expected ? ENOENT : 0;
		if (status != EFI_SUCCESS ||
		    mm_copy_from_user(domain->mm, &current, buffer + 192,
				      sizeof(current)))
			return EIO;
		if (current != target)
			continue;
		if (!expected)
			return EEXIST;
		uint8_t record[9];
		if (mm_copy_from_user(domain->mm, &address, buffer + 208,
				      sizeof(address)) ||
		    mm_copy_from_user(domain->mm, &producer, buffer + 216,
				      sizeof(producer)) ||
		    mm_copy_from_user(domain->mm, record, address,
				      sizeof(record)))
			return EFAULT;
		if (producer != interface || record[0] != type ||
		    record[1] != 4 || memcmp(record + 4, expected, 4) ||
		    record[8])
			return EIO;
		return 0;
	}
	return ELOOP;
}

static int find_config_record(efi_domain *domain, uintn_t address, size_t size,
			      efi_smbios_handle target, const char *expected)
{
	if (!size || size > 1024 * 1024 || address > UINTN_MAX - size)
		return EIO;
	for (size_t offset = 0; offset < size;) {
		efi_smbios_table_header header;
		if (size - offset < sizeof(header) ||
		    mm_copy_from_user(domain->mm, &header, address + offset,
				      sizeof(header)) ||
		    header.length < sizeof(header) ||
		    header.length > size - offset)
			return EIO;
		if (header.type == 127)
			return expected ? ENOENT : 0;
		if (header.handle == target) {
			uint8_t record[9];
			if (!expected)
				return EEXIST;
			if (size - offset < sizeof(record) ||
			    mm_copy_from_user(domain->mm, record,
					      address + offset, sizeof(record)))
				return EIO;
			return header.type == 0x80 && header.length == 4 &&
					       !memcmp(record + 4, expected,
						       4) &&
					       !record[8] ?
				       0 :
				       EIO;
		}
		offset += header.length;
		bool previous_zero = false, terminated = false;
		while (offset < size) {
			uint8_t byte;
			if (mm_copy_from_user(domain->mm, &byte,
					      address + offset, 1))
				return EFAULT;
			offset++;
			if (!byte && previous_zero) {
				terminated = true;
				break;
			}
			previous_zero = !byte;
		}
		if (!terminated)
			return EIO;
	}
	return EIO;
}

static int check_configuration_records(efi_domain *domain,
				       efi_smbios_handle target,
				       const char *expected)
{
	const efi_guid guid2 = { 0xEB9D2D31,
				 0x2D88,
				 0x11D3,
				 { 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1,
				   0x4D } };
	const efi_guid guid3 = { 0xF2FD1544,
				 0x9794,
				 0x4A2C,
				 { 0x99, 0x2E, 0xE5, 0xBB, 0xCF, 0x20, 0xE3,
				   0x94 } };
	unsigned found = 0;
	for (size_t index = 0; index < domain->configuration_count; index++) {
		uintn_t address = 0;
		size_t size = 0;
		if (!memcmp(&domain->configuration_guids[index], &guid2,
			    sizeof(guid2))) {
			smbios2_entry entry;
			if (mm_copy_from_user(
				    domain->mm, &entry,
				    domain->configuration_addresses[index],
				    sizeof(entry)))
				return EFAULT;
			address = entry.address;
			size = entry.table_length;
		} else if (!memcmp(&domain->configuration_guids[index], &guid3,
				   sizeof(guid3))) {
			smbios3_entry entry;
			if (mm_copy_from_user(
				    domain->mm, &entry,
				    domain->configuration_addresses[index],
				    sizeof(entry)))
				return EFAULT;
			address = entry.address;
			size = entry.maximum_size;
		} else
			continue;
		found++;
		if (find_config_record(domain, address, size, target, expected))
			return EIO;
	}
	return found ? 0 : ENOENT;
}

static int check_peer_isolation(efi_smbios_handle target)
{
	efi_domain *peer = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!peer)
		return ENOMEM;
	int result = efi_execution_tables_create(peer);
	if (!result)
		result = check_configuration_records(peer, target, NULL);
	(void)efi_domain_destroy(peer);
	efi_domain_unref(peer);
	return result;
}

static int check_external_configuration(efi_domain *domain, uintn_t interface,
					uintn_t buffer, efi_smbios_handle target)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid *guid = &guid3;
	uintn_t original = config_address(domain, guid);
	uint64_t args[8] = { interface, target };
	uint8_t saved, damaged = 0;

	if (!original) {
		guid = &guid2;
		original = config_address(domain, guid);
	}
	if (!original || efi_configuration_install(domain, guid, buffer + 512) != EFI_SUCCESS)
		return EIO;
	efi_status status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 2, args);
	efi_status restore = efi_configuration_install(domain, guid, original);
	if (status != EFI_ABORTED || restore != EFI_SUCCESS)
		return EIO;
	if (mm_copy_from_user(domain->mm, &saved, original, sizeof(saved)) ||
	    mm_copy_to_user(domain->mm, original, &damaged, sizeof(damaged)))
		return EFAULT;
	status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 2, args);
	int restored = mm_copy_to_user(domain->mm, original, &saved, sizeof(saved));
	if (status != EFI_INVALID_PARAMETER || restored ||
	    find_mutated_record(domain, interface, buffer, target, "old") ||
	    check_configuration_records(domain, target, "old"))
		return EIO;
	return 0;
}

static int check_first_record_address(efi_domain *domain, uintn_t interface,
				      uintn_t buffer, uintn_t expected)
{
	efi_smbios_handle current = EFI_SMBIOS_HANDLE_PI_RESERVED;
	uintn_t address = 0;
	uint64_t args[8] = { interface, buffer + 240, 0, buffer + 248, 0 };

	if (mm_copy_to_user(domain->mm, buffer + 240, &current, sizeof(current)))
		return EFAULT;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 3, args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &address, buffer + 248, sizeof(address)) ||
	    address != expected) {
		log_error("FAIL: SMBIOS mutation invalidates an unrelated record pointer");
		return EIO;
	}
	return 0;
}

static int mutation_test(efi_domain *domain, uintn_t interface, uintn_t buffer,
			 uintn_t first_address)
{
	uint8_t input[] = { 0x80, 4, 0, 0, 'o', 'l', 'd', 0, 0 };
	efi_smbios_handle assigned = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_smbios_handle automatic = EFI_SMBIOS_HANDLE_PI_RESERVED;
	uintn_t number = 1;
	uint64_t args[8] = { interface, interface, buffer + 64, buffer + 128 };
	if (mm_copy_to_user(domain->mm, buffer + 64, &assigned,
			    sizeof(assigned)) ||
	    mm_copy_to_user(domain->mm, buffer + 128, input, sizeof(input)))
		return EFAULT;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args) !=
	    EFI_SUCCESS) {
		log_error(
			"FAIL: SMBIOS Add rejects a valid domain-private record");
		return EIO;
	}
	if (mm_copy_from_user(domain->mm, &assigned, buffer + 64,
			      sizeof(assigned)) ||
	    assigned == EFI_SMBIOS_HANDLE_PI_RESERVED)
		return EIO;
	if (check_first_record_address(domain, interface, buffer, first_address))
		return EIO;
	if (find_mutated_record(domain, interface, buffer, assigned, "old")) {
		log_error("FAIL: SMBIOS Add is not visible through GetNext");
		return EIO;
	}
	if (check_configuration_records(domain, assigned, "old")) {
		log_error(
			"FAIL: SMBIOS Add is not visible in configuration tables");
		return EIO;
	}
	if (check_peer_isolation(assigned)) {
		log_error("FAIL: SMBIOS Add leaks into another domain");
		return EIO;
	}
	if (check_external_configuration(domain, interface, buffer, assigned)) {
		log_error("FAIL: SMBIOS mutation overwrites an external configuration");
		return EIO;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args) !=
	    EFI_ALREADY_STARTED) {
		log_error("FAIL: SMBIOS Add accepts a duplicate handle");
		return EIO;
	}
	if (mm_copy_to_user(domain->mm, buffer + 64, &automatic,
			    sizeof(automatic)))
		return EFAULT;
	args[3] = UINTN_MAX;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args) !=
	    EFI_INVALID_PARAMETER) {
		log_error("FAIL: SMBIOS Add accepts an invalid record pointer");
		return EIO;
	}
	const uint8_t invalid[] = { 0x80, 4, 0, 0, 0, 'x', 0, 0 };
	if (mm_copy_to_user(domain->mm, buffer + 64, &automatic, sizeof(automatic)) ||
	    mm_copy_to_user(domain->mm, buffer + 128, invalid, sizeof(invalid)))
		return EFAULT;
	args[3] = buffer + 128;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args) !=
	    EFI_INVALID_PARAMETER) {
		log_error("FAIL: SMBIOS Add accepts an empty first string");
		return EIO;
	}
	if (mm_copy_to_user(domain->mm, buffer + 64, &assigned,
			    sizeof(assigned)))
		return EFAULT;
	number = 0;
	if (mm_copy_to_user(domain->mm, buffer + 80, &number, sizeof(number)) ||
	    mm_copy_to_user(domain->mm, buffer + 160, "new", 4))
		return EFAULT;
	args[1] = buffer + 64;
	args[2] = buffer + 80;
	args[3] = buffer + 160;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 1, args) !=
	    EFI_NOT_FOUND) {
		log_error("FAIL: SMBIOS UpdateString accepts string number zero");
		return EIO;
	}
	if (check_first_record_address(domain, interface, buffer, first_address))
		return EIO;
	number = 1;
	if (mm_copy_to_user(domain->mm, buffer + 80, &number, sizeof(number)))
		return EFAULT;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 1, args) !=
	    EFI_SUCCESS) {
		log_error("FAIL: SMBIOS UpdateString rejects a valid string");
		return EIO;
	}
	if (check_first_record_address(domain, interface, buffer, first_address))
		return EIO;
	if (find_mutated_record(domain, interface, buffer, assigned, "new")) {
		log_error(
			"FAIL: SMBIOS UpdateString is not visible through GetNext");
		return EIO;
	}
	if (check_configuration_records(domain, assigned, "new")) {
		log_error(
			"FAIL: SMBIOS UpdateString is not visible in configuration tables");
		return EIO;
	}
	if (mm_copy_to_user(domain->mm, buffer + 180, "", 1))
		return EFAULT;
	args[3] = buffer + 180;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 1, args) != EFI_UNSUPPORTED ||
	    find_mutated_record(domain, interface, buffer, assigned, "new") ||
	    check_configuration_records(domain, assigned, "new")) {
		log_error("FAIL: SMBIOS empty string changes an existing record");
		return EIO;
	}
	args[1] = assigned;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 2, args) !=
	    EFI_SUCCESS) {
		log_error("FAIL: SMBIOS Remove rejects an added record");
		return EIO;
	}
	if (check_first_record_address(domain, interface, buffer, first_address))
		return EIO;
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 2, args) !=
	    EFI_INVALID_PARAMETER) {
		log_error("FAIL: SMBIOS Remove accepts a missing handle");
		return EIO;
	}
	if (find_mutated_record(domain, interface, buffer, assigned, NULL)) {
		log_error("FAIL: SMBIOS Remove leaves its record visible");
		return EIO;
	}
	if (check_configuration_records(domain, assigned, NULL)) {
		log_error(
			"FAIL: SMBIOS Remove leaves its configuration record visible");
		return EIO;
	}
	return 0;
}

static int remove_smbios_provider(efi_domain *domain)
{
	list *entry;

	efi_provider_discovery_stop(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	for (entry = list_first(domain->providers); entry; entry = list_next(entry)) {
		container_val(instance, entry, efi_provider_instance, node);
		if (instance->ops->type != EFI_PROVIDER_SMBIOS)
			continue;
		if (instance->calls) {
			mutex_unlock(&domain->provider_lock);
			return EBUSY;
		}
		list_obj_strip(&domain->providers, &instance->node);
		mutex_unlock(&domain->provider_lock);
		instance->ops->destroy(domain, instance->state);
		free(instance);
		return 0;
	}
	mutex_unlock(&domain->provider_lock);
	return ENOENT;
}

static void wait_for_discovery(efi_domain *domain)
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

static int absent_source_test(void)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid protocol = EFI_SMBIOS_PROTOCOL_GUID;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	uintn_t handle = 0, original2, original3;
	uint8_t saved, invalid = 0;
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain))
		goto out;
	original2 = config_address(domain, &guid2);
	original3 = config_address(domain, &guid3);
	if (!original2 && !original3)
		goto out;
	if (remove_smbios_provider(domain))
		goto out;
	if (config_address(domain, &guid2) &&
	    efi_configuration_install(domain, &guid2, 0) != EFI_SUCCESS)
		goto out;
	if (config_address(domain, &guid3) &&
	    efi_configuration_install(domain, &guid3, 0) != EFI_SUCCESS)
		goto out;
	int refresh = efi_providers_refresh(domain);
	if (refresh)
		log_error("SMBIOS absent-source provider refresh failed: %s", strerror(refresh));
	if (refresh || efi_protocol_first(domain, &protocol, &handle) != EFI_NOT_FOUND || handle)
		goto out;
	efi_provider_discovery_stop(domain);
	const efi_guid *damaged_guid = original3 ? &guid3 : &guid2;
	uintn_t damaged_address = original3 ? original3 : original2;

	if (mm_copy_from_user(domain->mm, &saved, damaged_address, sizeof(saved)) ||
	    mm_copy_to_user(domain->mm, damaged_address, &invalid, sizeof(invalid)) ||
	    efi_configuration_install(domain, damaged_guid, damaged_address) != EFI_SUCCESS)
		goto out;
	refresh = efi_providers_refresh(domain);
	if (refresh || efi_protocol_first(domain, &protocol, &handle) != EFI_NOT_FOUND || handle) {
		log_error("FAIL: EFI SMBIOS accepts a malformed source or prevents domain use");
		goto out;
	}
	if (mm_copy_to_user(domain->mm, damaged_address, &saved, sizeof(saved)) ||
	    (original2 && damaged_guid != &guid2 &&
	     efi_configuration_install(domain, &guid2, original2) != EFI_SUCCESS) ||
	    (original3 && damaged_guid != &guid3 &&
	     efi_configuration_install(domain, &guid3, original3) != EFI_SUCCESS))
		goto out;
	refresh = efi_providers_refresh(domain);
	if (refresh) {
		log_error("SMBIOS source restoration refresh failed: %s", strerror(refresh));
		goto out;
	}
	wait_for_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS || !handle) {
		log_error("FAIL: EFI SMBIOS protocol does not appear after a source is installed");
		goto out;
	}
	result = 0;
out:
	if (result)
		log_error("FAIL: EFI domain cannot initialize without an SMBIOS source");
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

static int smbios_protocol_selftest(void)
{
	const efi_guid guid = { 0x03583ff6,
				0xcb36,
				0x4940,
				{ 0x94, 0x7e, 0xb9, 0xb3, 0x9f, 0x4a, 0xfa,
				  0xf7 } };
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain)
		return ENOMEM;
	int result = efi_execution_tables_create(domain);
	uintn_t handle = 0;
	if (!result &&
	    efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS)
		result = ENOENT;
	if (!result && !handle)
		result = EIO;
	if (!result) {
		efi_smbios_protocol protocol = { 0 };
		efi_protocol_view view = { 0 };
		uintn_t memory = 0, buffer = 0, record_address = 0,
			producer = 1;
		efi_smbios_handle current = EFI_SMBIOS_HANDLE_PI_RESERVED;
		efi_smbios_table_header record = { 0 };
		uint64_t args[8] = { 0 };
		if (efi_protocol_view_get(domain, handle, &guid, &view) != EFI_SUCCESS)
			result = EIO;
		else if (efi_protocol_lookup(domain, handle, &guid, &memory) !=
			 EFI_SUCCESS)
			result = EIO;
		else if (mm_copy_from_user(domain->mm, &protocol, memory,
					   sizeof(protocol)))
			result = EIO;
		else if (!protocol.get_next)
			result = EIO;
		else if (efi_domain_allocate_owned(domain, efi_bs_data, 1,
						   VM_READ | VM_WRITE,
						   &buffer) != EFI_SUCCESS)
			result = ENOMEM;
		else if (mm_copy_to_user(domain->mm, buffer, &current,
					 sizeof(current)))
			result = EIO;
		else {
			args[0] = memory;
			args[1] = buffer;
			args[3] = buffer + 16;
			args[4] = buffer + 32;
			if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 3,
						args) != EFI_SUCCESS ||
			    mm_copy_from_user(domain->mm, &current, buffer,
					      sizeof(current)) ||
			    mm_copy_from_user(domain->mm, &record_address,
					      buffer + 16,
					      sizeof(record_address)) ||
			    mm_copy_from_user(domain->mm, &producer,
					      buffer + 32, sizeof(producer)) ||
			    mm_copy_from_user(domain->mm, &record,
					      record_address, sizeof(record)) ||
			    current != record.handle ||
			    record.length < sizeof(record) || producer)
				result = EIO;
			if (!result)
				result = first_record_matches_config(domain, &record);
			if (!result)
				result = enumeration_test(domain, memory,
							  buffer);
			if (!result)
				result = configuration_pair_test(domain);
			if (!result)
				result = absent_record_test(domain, memory,
							    buffer);
			if (!result)
				result = mutation_test(domain, memory, buffer, record_address);
			if (!result)
				result = configuration_exhaustion_test(domain);
		}
	}
	if (!result)
		result = absent_source_test();
	if (result)
		log_error("FAIL: EFI SMBIOS protocol self test failed");
	else
		log_info(
			"EFI SMBIOS protocol self test done: 1 passed, 0 failed");
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_protocol, "efi-smbios-protocol",
			 "EFI SMBIOS protocol", smbios_protocol_selftest,
			 SELFTEST_EXPLICIT);

static void smbios_release_context(void *context)
{
	efi_domain_unref(context);
}

static int smbios_native_selftest(void)
{
	char *argv[] = { "/efi/smbios-probe.efi", NULL };
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_AUTO);
	int result = EIO, code = -1;
	task *child, *pin;

	if (!domain)
		return ENOMEM;
	child = user_task_create_format_args("efi-smbios-probe", argv[0], argv,
					     NULL, "efi-arm64", efi_domain_ref(domain),
					     smbios_release_context);
	if (!child)
		goto done;
	pin = task_get(child);
	if (task_start(child))
		user_task_discard(child);
	else if (!task_join(child, &code) && !code && pin->image_status_valid &&
		 pin->image_status == EFI_SUCCESS)
		result = 0;
	task_put(pin);
done:
	if (result)
		log_error("FAIL: EFI SMBIOS native protocol probe failed");
	else
		log_info("EFI SMBIOS native protocol probe passed");
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_native, "efi-smbios-native",
			 "EFI SMBIOS native protocol", smbios_native_selftest,
			 SELFTEST_EXPLICIT);

static uint8_t checksum8(const void *data, size_t size)
{
	const uint8_t *bytes = data;
	uint8_t sum = 0;

	for (size_t index = 0; index < size; index++)
		sum += bytes[index];
	return sum;
}

static size_t largest_smbios_record(const uint8_t *data, size_t size)
{
	size_t largest = 0, offset = 0;

	while (offset < size) {
		const smbios_record *record = (const void *)(data + offset);
		size_t end = offset + record->length;

		while (end + 1 < size && (data[end] || data[end + 1]))
			end++;
		if (end + 1 >= size)
			return 0;
		end += 2;
		largest = MAX(largest, end - offset);
		offset = end;
	}
	return largest;
}

static int inconsistent_tables_test(void)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid protocol = EFI_SMBIOS_PROTOCOL_GUID;
	const uint8_t end_record[] = { 127, 4, 0xff, 0xff, 0, 0 };
	const uint8_t changed_table[] = { 0x81, 4, 1, 1, 0, 0, 127, 4, 0xff, 0xff, 0, 0 };
	const uint8_t input[] = { 0x80, 4, 0, 0, 'o', 'l', 'd', 0, 0 };
	efi_smbios_handle assigned = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	uintn_t page = UINT32_MAX, handle = 0, interface = 0, original3, scratch;
	smbios3_entry source3;
	uint8_t *payload = NULL;
	size_t used = 0, count = 0, pages;
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain))
		goto out;
	original3 = config_address(domain, &guid3);
	if (!original3 || mm_copy_from_user(domain->mm, &source3, original3, sizeof(source3)) ||
	    !source3.maximum_size || source3.maximum_size > UINT16_MAX ||
	    remove_smbios_provider(domain))
		goto out;
	pages = round_up((size_t)source3.maximum_size + 512, PAGE_SIZE) / PAGE_SIZE;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status = efi_allocate_locked(domain, allocate_max_address, efi_bs_data, pages,
		EFI_ALLOCATION_OWNED, VM_READ | VM_WRITE, &page);
	mutex_unlock(&domain->lock);
	if (status != EFI_SUCCESS)
		goto out;
	scratch = page + pages * PAGE_SIZE - 256;
	smbios2_entry entry = {
		.anchor = { '_', 'S', 'M', '_' },
		.length = sizeof(entry), .major = 2, .minor = 8,
		.maximum_record = sizeof(end_record),
		.intermediate = { '_', 'D', 'M', 'I', '_' },
		.table_length = sizeof(end_record), .address = page + 64,
		.structures = 1,
	};
	entry.intermediate_checksum = (uint8_t)-checksum8(entry.intermediate, 15);
	entry.checksum = (uint8_t)-checksum8(&entry, sizeof(entry));
	if (mm_copy_to_user(domain->mm, page, &entry, sizeof(entry)) ||
	    mm_copy_to_user(domain->mm, page + 64, end_record, sizeof(end_record)) ||
	    mm_copy_to_user(domain->mm, scratch, &assigned, sizeof(assigned)) ||
	    mm_copy_to_user(domain->mm, scratch + 32, input, sizeof(input)) ||
	    efi_configuration_install(domain, &guid2, page) != EFI_SUCCESS ||
	    efi_providers_refresh(domain) ||
	    efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS)
		goto out;
	uint64_t args[8] = { interface, 0, scratch, scratch + 32 };

	entry.table_length = sizeof(changed_table);
	entry.structures = 2;
	entry.intermediate_checksum = 0;
	entry.intermediate_checksum = (uint8_t)-checksum8(entry.intermediate, 15);
	entry.checksum = 0;
	entry.checksum = (uint8_t)-checksum8(&entry, sizeof(entry));
	if (mm_copy_to_user(domain->mm, page, &entry, sizeof(entry)) ||
	    mm_copy_to_user(domain->mm, page + 64, changed_table, sizeof(changed_table)))
		goto out;
	status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args);
	if (status == EFI_SUCCESS)
		log_error("SMBIOS Add accepted a source changed in place");
	if ((status != EFI_ABORTED && status != EFI_UNSUPPORTED) ||
	    config_address(domain, &guid2) != page ||
	    config_address(domain, &guid3) != original3)
		goto out;
	payload = malloc(source3.maximum_size);
	if (!payload || mm_copy_from_user(domain->mm, payload, source3.address,
					 source3.maximum_size) ||
	    smbios_validate_records(payload, source3.maximum_size, &used, &count) ||
	    !used || used > UINT16_MAX || count > UINT16_MAX)
		goto out;
	size_t largest = largest_smbios_record(payload, used);

	if (!largest || largest > UINT16_MAX)
		goto out;
	entry.table_length = used;
	entry.maximum_record = largest;
	entry.structures = count;
	entry.intermediate_checksum = 0;
	entry.intermediate_checksum = (uint8_t)-checksum8(entry.intermediate, 15);
	entry.checksum = 0;
	entry.checksum = (uint8_t)-checksum8(&entry, sizeof(entry));
	if (mm_copy_to_user(domain->mm, page, &entry, sizeof(entry)) ||
	    mm_copy_to_user(domain->mm, page + 64, payload, used) ||
	    remove_smbios_provider(domain) || efi_providers_refresh(domain))
		goto out;
	wait_for_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS)
		goto out;
	args[0] = interface;
	status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args);
	int read_result = mm_copy_from_user(domain->mm, &assigned, scratch, sizeof(assigned));
	int table_result = status == EFI_SUCCESS && !read_result ?
		check_configuration_records(domain, assigned, "old") : 0;
	if (status != EFI_SUCCESS || read_result ||
	    assigned == EFI_SMBIOS_HANDLE_PI_RESERVED || table_result) {
		log_error("FAIL: matching SMBIOS tables: status=%#llx read=%d handle=%#x table=%d",
			  (unsigned long long)status, read_result, assigned, table_result);
		goto out;
	}
	result = 0;
out:
	free(payload);
	if (result)
		log_error("FAIL: SMBIOS divergent-table self test failed");
	else
		log_info("EFI SMBIOS divergent tables self test done: 1 passed, 0 failed");
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_divergent, "efi-smbios-divergent",
			 "EFI SMBIOS divergent tables", inconsistent_tables_test,
			 SELFTEST_EXPLICIT);

static int independent_tables_test(void)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid protocol = EFI_SMBIOS_PROTOCOL_GUID;
	const uint8_t table2[] = {
		0x81, 4, 0x00, 0x01, 0, 0, 0x82, 4, 0x00, 0xe0, 0, 0,
		127, 4, 0xff, 0xff, 0, 0,
	};
	const uint8_t input[] = { 0x80, 4, 0, 0, 'o', 'l', 'd', 0, 0 };
	efi_smbios_handle assigned = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	efi_smbios_table_header original, retained;
	uintn_t page = UINT32_MAX, handle = 0, interface = 0;
	smbios2_entry entry2;
	smbios3_entry entry3;
	uint8_t prefix[6];
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain) ||
	    mm_copy_from_user(domain->mm, &entry3, config_address(domain, &guid3), sizeof(entry3)) ||
	    mm_copy_from_user(domain->mm, &original, entry3.address, sizeof(original)) ||
	    remove_smbios_provider(domain))
		goto out;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status = efi_allocate_locked(domain, allocate_max_address, efi_bs_data, 1,
		EFI_ALLOCATION_OWNED, VM_READ | VM_WRITE, &page);
	mutex_unlock(&domain->lock);
	if (status != EFI_SUCCESS)
		goto out;
	entry2 = (smbios2_entry){
		.anchor = { '_', 'S', 'M', '_' }, .length = sizeof(entry2),
		.major = 2, .minor = 8, .maximum_record = 6,
		.intermediate = { '_', 'D', 'M', 'I', '_' },
		.table_length = sizeof(table2), .address = page + 64, .structures = 3,
	};
	entry2.intermediate_checksum = (uint8_t)-checksum8(entry2.intermediate, 15);
	entry2.checksum = (uint8_t)-checksum8(&entry2, sizeof(entry2));
	if (mm_copy_to_user(domain->mm, page, &entry2, sizeof(entry2)) ||
	    mm_copy_to_user(domain->mm, page + 64, table2, sizeof(table2)) ||
	    mm_copy_to_user(domain->mm, page + 128, &assigned, sizeof(assigned)) ||
	    mm_copy_to_user(domain->mm, page + 160, input, sizeof(input)) ||
	    efi_configuration_install(domain, &guid2, page) != EFI_SUCCESS ||
	    efi_providers_refresh(domain))
		goto out;
	wait_for_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS)
		goto out;
	uint64_t args[8] = { interface, 0, page + 128, page + 160 };
	status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args);
	if (status != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &assigned, page + 128, sizeof(assigned)) ||
	    mm_copy_from_user(domain->mm, &entry2, config_address(domain, &guid2), sizeof(entry2)) ||
	    mm_copy_from_user(domain->mm, &entry3, config_address(domain, &guid3), sizeof(entry3)) ||
	    mm_copy_from_user(domain->mm, prefix, entry2.address, sizeof(prefix)) ||
	    mm_copy_from_user(domain->mm, &retained, entry3.address, sizeof(retained)) ||
	    memcmp(prefix, table2, sizeof(prefix)) || memcmp(&retained, &original, sizeof(original)) ||
	    check_configuration_records(domain, assigned, "old")) {
		log_error("FAIL: valid distinct SMBIOS tables cannot preserve their records: %#llx",
			  (unsigned long long)status);
		goto out;
	}
	efi_smbios_handle cursor = EFI_SMBIOS_HANDLE_PI_RESERVED, duplicate = 0xe000;
	efi_smbios_type type = 0x82;
	uintn_t record_address = 0;
	uint64_t next_args[8] = { interface, page + 192, page + 200, page + 208, 0 };
	uint64_t duplicate_args[8] = { interface, 0, page + 216, page + 160 };
	if (mm_copy_to_user(domain->mm, page + 192, &cursor, sizeof(cursor)) ||
	    mm_copy_to_user(domain->mm, page + 200, &type, sizeof(type)) ||
	    mm_copy_to_user(domain->mm, page + 216, &duplicate, sizeof(duplicate)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 3, next_args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &cursor, page + 192, sizeof(cursor)) ||
	    mm_copy_from_user(domain->mm, &record_address, page + 208, sizeof(record_address)) ||
	    mm_copy_from_user(domain->mm, prefix, record_address, sizeof(prefix)) ||
	    cursor != duplicate || memcmp(prefix, table2 + 6, sizeof(prefix)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, duplicate_args) != EFI_ALREADY_STARTED) {
		log_error("FAIL: SMBIOS enumeration and handle allocation omit 2.x-only records");
		goto out;
	}
	efi_smbios_handle conflict = 0x100;
	uintn_t string_number = 1;
	const char replacement[] = "new";
	uint64_t update_args[8] = { interface, page + 232, page + 240, page + 256 };
	if (mm_copy_to_user(domain->mm, page + 232, &conflict, sizeof(conflict)) ||
	    mm_copy_to_user(domain->mm, page + 240, &string_number, sizeof(string_number)) ||
	    mm_copy_to_user(domain->mm, page + 256, replacement, sizeof(replacement)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 1, update_args) != EFI_NOT_FOUND) {
		log_error("FAIL: SMBIOS conflicting record must report missing string");
		goto out;
	}
	result = 0;
out:
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_independent, "efi-smbios-independent",
			 "EFI SMBIOS independent tables", independent_tables_test,
			 SELFTEST_EXPLICIT);

static int first_string_matches(efi_domain *domain, uintn_t address, size_t size,
		efi_smbios_handle handle, const char *expected)
{
	uint8_t *data = malloc(size);
	size_t used = 0, count = 0;
	int result = EIO;

	if (!data)
		return ENOMEM;
	if (mm_copy_from_user(domain->mm, data, address, size) ||
	    smbios_validate_records(data, size, &used, &count))
		goto out;
	for (size_t offset = 0; offset < used;) {
		const efi_smbios_table_header *header = (const void *)(data + offset);
		size_t end = offset + header->length;

		if (header->handle == handle) {
			if (end + strlen(expected) < used &&
			    !memcmp(data + end, expected, strlen(expected) + 1))
				result = 0;
			break;
		}
		while (end + 1 < used && (data[end] || data[end + 1]))
			end++;
		offset = end + 2;
	}
out:
	free(data);
	return result;
}

static int conflicting_string_test(void)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid protocol = EFI_SMBIOS_PROTOCOL_GUID;
	const char replacement[] = "new";
	efi_smbios_handle target = 1;
	uintn_t number = 1, page = UINT32_MAX, handle = 0, interface = 0, scratch;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	smbios2_entry entry2;
	smbios3_entry entry3;
	uint8_t *payload = NULL;
	size_t used = 0, count = 0, pages, largest;
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain) ||
	    mm_copy_from_user(domain->mm, &entry3, config_address(domain, &guid3), sizeof(entry3)) ||
	    !entry3.maximum_size || entry3.maximum_size > UINT16_MAX ||
	    remove_smbios_provider(domain))
		goto out;
	payload = malloc(entry3.maximum_size);
	if (!payload || mm_copy_from_user(domain->mm, payload, entry3.address, entry3.maximum_size) ||
	    smbios_validate_records(payload, entry3.maximum_size, &used, &count) ||
	    !used || used > UINT16_MAX || count > UINT16_MAX)
		goto out;
	largest = largest_smbios_record(payload, used);
	if (!largest || largest > UINT16_MAX)
		goto out;
	bool changed = false;
	for (size_t offset = 0; offset < used;) {
		efi_smbios_table_header *header = (void *)(payload + offset);
		size_t end = offset + header->length;

		if (header->handle == target && end < used && payload[end]) {
			payload[end] = payload[end] == 'X' ? 'Y' : 'X';
			changed = true;
			break;
		}
		while (end + 1 < used && (payload[end] || payload[end + 1]))
			end++;
		offset = end + 2;
	}
	if (!changed)
		goto out;
	pages = round_up((size_t)entry3.maximum_size + 512, PAGE_SIZE) / PAGE_SIZE;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status = efi_allocate_locked(domain, allocate_max_address, efi_bs_data, pages,
		EFI_ALLOCATION_OWNED, VM_READ | VM_WRITE, &page);
	mutex_unlock(&domain->lock);
	if (status != EFI_SUCCESS)
		goto out;
	scratch = page + pages * PAGE_SIZE - 256;
	entry2 = (smbios2_entry){
		.anchor = { '_', 'S', 'M', '_' }, .length = sizeof(entry2),
		.major = 2, .minor = 8, .maximum_record = largest,
		.intermediate = { '_', 'D', 'M', 'I', '_' },
		.table_length = used, .address = page + 64, .structures = count,
	};
	entry2.intermediate_checksum = (uint8_t)-checksum8(entry2.intermediate, 15);
	entry2.checksum = (uint8_t)-checksum8(&entry2, sizeof(entry2));
	if (mm_copy_to_user(domain->mm, page, &entry2, sizeof(entry2)) ||
	    mm_copy_to_user(domain->mm, page + 64, payload, used) ||
	    mm_copy_to_user(domain->mm, scratch, &target, sizeof(target)) ||
	    mm_copy_to_user(domain->mm, scratch + 8, &number, sizeof(number)) ||
	    mm_copy_to_user(domain->mm, scratch + 32, replacement, sizeof(replacement)) ||
	    efi_configuration_install(domain, &guid2, page) != EFI_SUCCESS ||
	    efi_providers_refresh(domain))
		goto out;
	wait_for_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS)
		goto out;
	uint64_t args[8] = { interface, scratch, scratch + 8, scratch + 32 };
	status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 1, args);
	if (status != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &entry2, config_address(domain, &guid2), sizeof(entry2)) ||
	    mm_copy_from_user(domain->mm, &entry3, config_address(domain, &guid3), sizeof(entry3)) ||
	    first_string_matches(domain, entry2.address, entry2.table_length, target, replacement) ||
	    first_string_matches(domain, entry3.address, entry3.maximum_size, target, replacement)) {
		log_error("FAIL: SMBIOS conflicting string update failed: %#llx",
			  (unsigned long long)status);
		goto out;
	}
	result = 0;
out:
	free(payload);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_conflicting_string, "efi-smbios-conflicting-string",
			 "EFI SMBIOS conflicting string", conflicting_string_test,
			 SELFTEST_EXPLICIT);

static int configuration_attributes_view_test(void)
{
	const efi_guid attributes = EFI_MEMORY_ATTRIBUTES_TABLE_GUID;
	const efi_guid marker = { 0xd0808ed5, 0x84d1, 0x4a3f,
		{ 0xad, 0x83, 0x33, 0xa9, 0xee, 0x11, 0x01, 0x01 } };
	efi_configuration_table before[EFI_CONFIGURATION_CAPACITY];
	efi_configuration_table after[EFI_CONFIGURATION_CAPACITY];
	efi_memory_attributes_table original, retained;
	uintn_t marker_page = 0, growth = 0, attribute_address;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain))
		goto out;
	wait_for_discovery(domain);
	if (efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
				      &marker_page) != EFI_SUCCESS ||
	    efi_configuration_install(domain, &marker, marker_page) != EFI_SUCCESS ||
	    efi_configuration_refresh_memory_attributes(domain) != EFI_SUCCESS)
		goto out;
	efi_execution_tables *tables = (void *)mm_phys_to_virt(domain->tables);
	efi_system_table snapshot = tables->system;
	attribute_address = config_address(domain, &attributes);
	if (snapshot.entries > ARRAY_SIZE(before) || !attribute_address ||
	    mm_copy_from_user(domain->mm, before, (uintn_t)snapshot.cfg_table,
			      snapshot.entries * sizeof(before[0])) ||
	    mm_copy_from_user(domain->mm, &original, attribute_address, sizeof(original)) ||
	    efi_domain_allocate_owned(domain, efi_rs_data, 160, VM_READ | VM_WRITE,
				      &growth) != EFI_SUCCESS)
		goto out;
	for (size_t index = 0; index < 160; index += 2)
		if (efi_domain_protect_owned(domain, growth + index * PAGE_SIZE, 1,
					     efi_rs_data, VM_READ) != EFI_SUCCESS)
			goto out;
	if (efi_configuration_refresh_memory_attributes(domain) != EFI_SUCCESS)
		goto out;
	if (mm_copy_from_user(domain->mm, after, (uintn_t)snapshot.cfg_table,
			      snapshot.entries * sizeof(after[0])) ||
	    memcmp(before, after, snapshot.entries * sizeof(before[0])) ||
	    mm_copy_from_user(domain->mm, &retained, attribute_address, sizeof(retained)) ||
	    memcmp(&original, &retained, sizeof(original))) {
		log_error("FAIL: memory attributes refresh invalidates retained configuration");
		goto out;
	}
	result = 0;
out:
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_configuration_attributes_view, "efi-configuration-attributes-view",
			 "EFI retained memory attributes view", configuration_attributes_view_test,
			 SELFTEST_EXPLICIT);

static int configuration_attributes_churn_test(void)
{
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	uintn_t page = 0;
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain))
		goto out;
	wait_for_discovery(domain);
	for (unsigned index = 0; index < 80; index++) {
		if (efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
					      &page) != EFI_SUCCESS ||
		    efi_configuration_refresh_memory_attributes(domain) != EFI_SUCCESS) {
			log_error("FAIL: memory attributes refresh exhausted views after %u changes", index);
			goto out;
		}
		if (efi_domain_free_owned(domain, page, 1) != EFI_SUCCESS)
			goto out;
		page = 0;
	}
	result = 0;
out:
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_configuration_attributes_churn, "efi-configuration-attributes-churn",
			 "EFI memory attributes churn", configuration_attributes_churn_test,
			 SELFTEST_EXPLICIT);

static bool table_contains_handle(const uint8_t *data, size_t size, uint16_t handle)
{
	for (size_t offset = 0; offset + sizeof(efi_smbios_table_header) <= size;) {
		const efi_smbios_table_header *header = (const void *)(data + offset);
		if (header->length < sizeof(*header) || header->length > size - offset)
			return false;
		if (header->handle == handle)
			return true;
		size_t end = offset + header->length;
		while (end + 1 < size && (data[end] || data[end + 1]))
			end++;
		if (end + 1 >= size || header->type == 127)
			return false;
		offset = end + 2;
	}
	return false;
}

static int full_32bit_table_test(void)
{
	const efi_guid guid2 = { 0xeb9d2d31, 0x2d88, 0x11d3,
		{ 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid protocol = EFI_SMBIOS_PROTOCOL_GUID;
	const uint8_t input[] = { 0x83, 4, 0, 0, 'n', 'e', 'w', 0, 0 };
	const size_t size = UINT16_MAX - 2;
	efi_smbios_handle assigned = EFI_SMBIOS_HANDLE_PI_RESERVED;
	uintn_t page = UINT32_MAX, handle = 0, interface = 0;
	size_t pages = round_up(size + 512, PAGE_SIZE) / PAGE_SIZE;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	uint8_t *payload = NULL, *published = NULL;
	smbios2_entry entry2;
	smbios3_entry entry3;
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain) || !config_address(domain, &guid3) ||
	    remove_smbios_provider(domain))
		goto out;
	payload = zalloc(size);
	if (!payload)
		goto out;
	memset(payload + 4, 'a', size - 12);
	payload[0] = 0x82;
	payload[1] = 4;
	payload[2] = 0x00;
	payload[3] = 0xe0;
	memcpy(payload + size - 6, (uint8_t[]){ 127, 4, 0xff, 0xff, 0, 0 }, 6);
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status = efi_allocate_locked(domain, allocate_max_address, efi_bs_data,
		pages, EFI_ALLOCATION_OWNED, VM_READ | VM_WRITE, &page);
	mutex_unlock(&domain->lock);
	if (status != EFI_SUCCESS)
		goto out;
	entry2 = (smbios2_entry){
		.anchor = { '_', 'S', 'M', '_' }, .length = sizeof(entry2),
		.major = 2, .minor = 8, .maximum_record = size - 6,
		.intermediate = { '_', 'D', 'M', 'I', '_' },
		.table_length = size, .address = page + 64, .structures = 2,
	};
	entry2.intermediate_checksum = (uint8_t)-checksum8(entry2.intermediate, 15);
	entry2.checksum = (uint8_t)-checksum8(&entry2, sizeof(entry2));
	uintn_t scratch = page + pages * PAGE_SIZE - 256;
	if (mm_copy_to_user(domain->mm, page, &entry2, sizeof(entry2)) ||
	    mm_copy_to_user(domain->mm, page + 64, payload, size) ||
	    mm_copy_to_user(domain->mm, scratch, &assigned, sizeof(assigned)) ||
	    mm_copy_to_user(domain->mm, scratch + 32, input, sizeof(input)) ||
	    efi_configuration_install(domain, &guid2, page) != EFI_SUCCESS ||
	    efi_providers_refresh(domain))
		goto out;
	wait_for_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS)
		goto out;
	uint64_t args[8] = { interface, 0, scratch, scratch + 32 };
	status = efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args);
	if (status != EFI_SUCCESS) {
		log_error("FAIL: full SMBIOS2 must not prevent SMBIOS3 addition: %#llx",
			  (unsigned long long)status);
		goto out;
	}
	if (mm_copy_from_user(domain->mm, &assigned, scratch, sizeof(assigned)) ||
	    mm_copy_from_user(domain->mm, &entry2, config_address(domain, &guid2), sizeof(entry2)) ||
	    mm_copy_from_user(domain->mm, &entry3, config_address(domain, &guid3), sizeof(entry3)) ||
	    entry2.table_length > size || !entry3.maximum_size ||
	    entry3.maximum_size > 1024U * 1024U)
		goto out;
	published = malloc(entry3.maximum_size);
	if (!published || mm_copy_from_user(domain->mm, published, entry3.address, entry3.maximum_size) ||
	    !table_contains_handle(published, entry3.maximum_size, assigned) ||
	    mm_copy_from_user(domain->mm, payload, entry2.address, entry2.table_length) ||
	    table_contains_handle(payload, entry2.table_length, assigned)) {
		log_error("FAIL: SMBIOS table membership after full SMBIOS2 addition");
		goto out;
	}
	result = 0;
out:
	free(published);
	free(payload);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_full_32bit_table, "efi-smbios-full-32bit-table",
			 "EFI SMBIOS full 32-bit table", full_32bit_table_test,
			 SELFTEST_EXPLICIT);

static int published_table_lifetime_test(void)
{
	const efi_guid guid3 = { 0xf2fd1544, 0x9794, 0x4a2c,
		{ 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
	const efi_guid protocol = EFI_SMBIOS_PROTOCOL_GUID;
	const uint8_t input[] = { 0x83, 4, 0, 0, 'o', 'l', 'd', 0, 0 };
	efi_smbios_handle assigned = EFI_SMBIOS_HANDLE_PI_RESERVED;
	smbios3_entry before, after;
	uintn_t page = 0, handle = 0, interface = 0, entry;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	int result = EIO;

	if (!domain)
		return ENOMEM;
	if (efi_execution_tables_create(domain))
		goto out;
	wait_for_discovery(domain);
	if (efi_protocol_first(domain, &protocol, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &protocol, &interface) != EFI_SUCCESS ||
	    efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
				      &page) != EFI_SUCCESS ||
	    mm_copy_to_user(domain->mm, page, &assigned, sizeof(assigned)) ||
	    mm_copy_to_user(domain->mm, page + 32, input, sizeof(input)))
		goto out;
	uint64_t args[8] = { interface, 0, page, page + 32 };
	if (efi_provider_invoke(domain, EFI_PROVIDER_SMBIOS, 0, args) != EFI_SUCCESS)
		goto out;
	entry = config_address(domain, &guid3);
	if (!entry ||
	    mm_copy_from_user(domain->mm, &before, entry, sizeof(before)) ||
	    remove_smbios_provider(domain))
		goto out;
	if (config_address(domain, &guid3) != entry ||
	    mm_copy_from_user(domain->mm, &after, entry, sizeof(after)) ||
	    memcmp(&before, &after, sizeof(before))) {
		log_error("FAIL: published SMBIOS table invalid after provider removal");
		goto out;
	}
	size_t count = domain->pages + 64;
	efi_memory_descriptor *map = calloc(count, sizeof(*map));
	uint64_t generation;
	bool retained = false;
	if (!map || efi_domain_memory_snapshot(domain, map, &count, &generation) != EFI_SUCCESS) {
		free(map);
		goto out;
	}
	for (size_t index = 0; index < count; index++)
		if (map[index].physical_start.uintn <= entry &&
		    entry - map[index].physical_start.uintn < map[index].pages * PAGE_SIZE &&
		    map[index].type == efi_acpi_reclaim_memory)
			retained = true;
	free(map);
	if (!retained) {
		log_error("FAIL: published SMBIOS table released after provider removal");
		goto out;
	}
	uint8_t marker;
	if (mm_copy_from_user(domain->mm, &marker, before.address, sizeof(marker))) {
		log_error("FAIL: published SMBIOS payload invalid after provider removal");
		goto out;
	}
	result = 0;
out:
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_smbios_table_lifetime, "efi-smbios-table-lifetime",
			 "EFI SMBIOS table lifetime", published_table_lifetime_test,
			 SELFTEST_EXPLICIT);
