/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../provider-private.h"
#include "../../execution/execution-private.h"
#include <kernel/firmware/table.h>
#include <kernel/firmware/smbios.h>
#include <kernel/firmware/efi-protocol.h>
#include <efi/protocols/smbios.h>
#include <stdlib.h>
#include <string.h>

#define SMBIOS_RECORD_LIMIT 2048U
#define SMBIOS_RECORD_PAGES_LIMIT 4096U
#define SMBIOS_TABLE_PAGES_LIMIT 4096U

typedef enum smbios_method {
	SMBIOS_ADD,
	SMBIOS_UPDATE_STRING,
	SMBIOS_REMOVE,
	SMBIOS_GET_NEXT,
	SMBIOS_METHOD_COUNT,
} smbios_method;

typedef struct smbios_record_state {
	struct smbios_record_state *next;
	uintn_t address;
	uintn_t producer;
	size_t pages;
	size_t size;
	size_t alternate_size;
	uint8_t *alternate;
	unsigned views;
	uint8_t data[];
} smbios_record_state;

typedef struct smbios_table_allocation {
	struct smbios_table_allocation *next;
	uintn_t address;
	size_t pages;
} smbios_table_allocation;

typedef struct smbios_state {
	uintn_t stubs;
	uintn_t backing;
	uintn_t handle;
	uintn_t configuration[2];
	smbios_record_state *records;
	smbios_table_allocation *tables;
	size_t record_count;
	size_t record_pages;
	size_t table_pages;
	size_t record_size;
	size_t record_offset;
	uint8_t *snapshot;
	size_t snapshot_size;
	uint8_t major;
	uint8_t minor;
} smbios_state;

static size_t record_end(const uint8_t *data, size_t size, size_t offset);

static uint8_t entry_checksum(const void *data, size_t size)
{
	const uint8_t *bytes = data;
	uint8_t sum = 0;

	for (size_t index = 0; index < size; index++)
		sum += bytes[index];
	return sum;
}

static int snapshot_table(efi_domain *domain, smbios_state *state, bool version2)
{
	const efi_guid guid2 = {0xeb9d2d31, 0x2d88, 0x11d3,
		{0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};
	const efi_guid guid3 = {0xf2fd1544, 0x9794, 0x4a2c,
		{0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94}};
	uint8_t header[64] = {0};
	uintn_t entry_address = 0, data_address = 0;
	uintn_t configurations[2] = {0};
	size_t entry_size = 0, data_size = 0, used = 0, count = 0;
	uint16_t structures = 0;
	bool smbios3 = false;
	int result = EINVAL;

	mutex_lock_uninterruptible(&domain->lock);
	for (size_t index = 0; index < domain->configuration_count; index++) {
		if (!memcmp(&domain->configuration_guids[index], &guid3, sizeof(guid3))) {
			configurations[1] = domain->configuration_addresses[index];
			continue;
		}
		if (!memcmp(&domain->configuration_guids[index], &guid2, sizeof(guid2)))
			configurations[0] = domain->configuration_addresses[index];
	}
	smbios3 = !version2 && configurations[1] != 0;
	entry_address = configurations[smbios3 ? 1 : 0];
	state->configuration[0] = configurations[0];
	state->configuration[1] = configurations[1];
	if (!entry_address) {
		result = ENODEV;
		goto done;
	}
	size_t minimum = smbios3 ? sizeof(smbios3_entry) : sizeof(smbios2_entry);
	if (mm_copy_from_user(domain->mm, header, entry_address, minimum))
		goto done;
	entry_size = smbios3 ? ((smbios3_entry *)header)->length :
		((smbios2_entry *)header)->length;
	if (entry_size < minimum || entry_size > sizeof(header) ||
		mm_copy_from_user(domain->mm, header, entry_address, entry_size))
		goto done;
	if (smbios3) {
		const smbios3_entry *entry = (void *)header;
		if (memcmp(entry->anchor, "_SM3_", 5) || entry->length != entry_size ||
			entry->reserved || entry_checksum(header, entry_size) ||
			entry->address > UINTN_MAX)
			goto done;
		state->major = entry->major;
		state->minor = entry->minor;
		data_address = entry->address;
		data_size = entry->maximum_size;
	} else {
		const smbios2_entry *entry = (void *)header;
		if (memcmp(entry->anchor, "_SM_", 4) || entry->length != entry_size ||
			memcmp(entry->intermediate, "_DMI_", 5) ||
			entry_checksum(entry->intermediate, 15) ||
			entry_checksum(header, entry_size))
			goto done;
		state->major = entry->major;
		state->minor = entry->minor;
		data_address = entry->address;
		data_size = entry->table_length;
		structures = entry->structures;
	}
	if (!data_size || data_size > 1024U * 1024U ||
		data_address > UINTN_MAX - data_size)
		goto done;
	state->record_offset = round_up(entry_size, 16);
	state->snapshot_size = state->record_offset + data_size;
	state->snapshot = zalloc(state->snapshot_size);
	if (!state->snapshot) {
		result = ENOMEM;
		goto done;
	}
	memcpy(state->snapshot, header, entry_size);
	if (mm_copy_from_user(domain->mm, state->snapshot + state->record_offset,
			data_address, data_size))
		goto done;
	result = 0;
done:
	mutex_unlock(&domain->lock);
	if (result)
		return result;
	result = smbios_validate_records(state->snapshot + state->record_offset,
		data_size, &used, &count);
	if (result)
		return result;
	if (!smbios3 && (used != data_size || count != structures))
		return EINVAL;
	state->record_size = used;
	state->snapshot_size = state->record_offset + used;
	return 0;
}

static void destroy_smbios(efi_domain *domain, void *data)
{
	smbios_state *state = data;
	if (!state)
		return;
	if (state->handle)
		efi_protocol_remove_handle(domain, state->handle);
	while (state->records) {
		smbios_record_state *record = state->records;
		state->records = record->next;
		(void)efi_domain_free_owned(domain, record->address, record->pages);
		free(record->alternate);
		free(record);
	}
	while (state->tables) {
		smbios_table_allocation *table = state->tables;
		state->tables = table->next;
		free(table);
	}
	if (state->backing)
		(void)efi_domain_free_owned(domain, state->backing, 1);
	if (state->stubs)
		(void)efi_domain_free_owned(domain, state->stubs, 1);
	free(state->snapshot);
	free(state);
}

static int load_records(efi_domain *domain, smbios_state *state,
		const uint8_t *data, size_t data_size, unsigned view)
{
	smbios_record_state **tail = &state->records;
	size_t offset = 0;
	while (*tail)
		tail = &(*tail)->next;

	while (offset < data_size) {
		size_t end = record_end(data, data_size, offset);
		if (!end)
			return EINVAL;
		const efi_smbios_table_header *header = (void *)(data + offset);
		if (header->type == 127)
			return 0;
		size_t size = end - offset;
		smbios_record_state *existing = state->records;
		while (existing && ((efi_smbios_table_header *)existing->data)->handle != header->handle)
			existing = existing->next;
		if (existing) {
			if (existing->size != size || memcmp(existing->data, data + offset, size)) {
				existing->alternate = malloc(size);
				if (!existing->alternate)
					return ENOMEM;
				memcpy(existing->alternate, data + offset, size);
				existing->alternate_size = size;
			}
			existing->views |= view;
			offset = end;
			continue;
		}
		smbios_record_state *record = zalloc(sizeof(*record) + size);
		if (!record)
			return ENOMEM;
		record->size = size;
		record->views = view;
		record->pages = round_up(size, PAGE_SIZE) / PAGE_SIZE;
		if (state->record_count >= SMBIOS_RECORD_LIMIT ||
			record->pages > SMBIOS_RECORD_PAGES_LIMIT - state->record_pages) {
			free(record);
			return ENOSPC;
		}
		memcpy(record->data, data + offset, size);
		efi_status status = efi_domain_allocate_owned(domain, efi_bs_data,
			record->pages, VM_READ | VM_WRITE, &record->address);
		if (status != EFI_SUCCESS) {
			free(record);
			return ENOMEM;
		}
		if (mm_copy_to_user(domain->mm, record->address, record->data, size)) {
			(void)efi_domain_free_owned(domain, record->address, record->pages);
			free(record);
			return EFAULT;
		}
		*tail = record;
		tail = &record->next;
		state->record_count++;
		state->record_pages += record->pages;
		offset = end;
	}
	return EINVAL;
}

static int create_smbios(efi_domain *domain, void **output)
{
	smbios_state *state = zalloc(sizeof(*state));
	if (!state)
		return ENOMEM;
	int result = snapshot_table(domain, state, false);
	if (result)
		goto fail;
	result = load_records(domain, state, state->snapshot + state->record_offset,
		state->record_size, state->configuration[1] ? 2U : 1U);
	if (result)
		goto fail;
	if (state->configuration[0] && state->configuration[1]) {
		smbios_state second = {0};
		result = snapshot_table(domain, &second, true);
		if (!result && (second.configuration[0] != state->configuration[0] ||
			second.configuration[1] != state->configuration[1]))
			result = EINVAL;
		if (!result)
			result = load_records(domain, state, second.snapshot + second.record_offset,
				second.record_size, 1U);
		free(second.snapshot);
		if (result)
			goto fail;
	}
	efi_status status = efi_provider_stubs_create(domain, EFI_PROVIDER_SMBIOS,
			SMBIOS_METHOD_COUNT, &state->stubs);
	if (status == EFI_SUCCESS)
		status = efi_domain_allocate_owned(domain, efi_bs_data, 1,
			VM_READ | VM_WRITE, &state->backing);
	if (status != EFI_SUCCESS)
		goto fail;
	const efi_smbios_protocol protocol = {
		.add = (efi_smbios_add_t)state->stubs,
		.update_string = (efi_smbios_update_string_t)(state->stubs +
			SMBIOS_UPDATE_STRING * EFI_PROVIDER_STUB_SIZE),
		.remove = (efi_smbios_remove_t)(state->stubs +
			SMBIOS_REMOVE * EFI_PROVIDER_STUB_SIZE),
		.get_next = (efi_smbios_get_next_t)(state->stubs +
			SMBIOS_GET_NEXT * EFI_PROVIDER_STUB_SIZE),
		.major_version = state->major,
		.minor_version = state->minor,
	};
	if (mm_copy_to_user(domain->mm, state->backing, &protocol,
			sizeof(protocol))) {
		result = EFAULT;
		goto fail;
	}
	state->handle = state->backing;
	efi_protocol_binding binding = {gEfiSmbiosProtocolGuid, state->backing};
	status = efi_protocol_install_many(domain, &state->handle, &binding, 1,
			false, true, NULL, NULL);
	if (status != EFI_SUCCESS) {
		result = status == EFI_OUT_OF_RESOURCES ? ENOMEM : EIO;
		goto fail;
	}
	*output = state;
	return 0;
fail:
	destroy_smbios(domain, state);
	return result ? result : ENOMEM;
}

static int create_optional_smbios(efi_domain *domain, void **output)
{
	(void)domain;
	smbios_state *state = zalloc(sizeof(*state));

	if (!state)
		return ENOMEM;
	*output = state;
	return 0;
}

static int refresh_smbios(efi_domain *domain, void *data,
		efi_provider_refresh_kind kind)
{
	smbios_state *state = data;
	void *candidate = NULL;

	(void)kind;
	if (state->handle)
		return 0;
	int result = create_smbios(domain, &candidate);

	if (result == ENODEV || result == EINVAL || result == ENOSPC)
		return 0;
	if (result)
		return result;
	*state = *(smbios_state *)candidate;
	free(candidate);
	return 0;
}

static size_t record_end(const uint8_t *data, size_t size, size_t offset)
{
	if (offset > size || size - offset < sizeof(efi_smbios_table_header))
		return 0;
	const efi_smbios_table_header *record = (void *)(data + offset);
	if (record->length < sizeof(*record) || record->length > size - offset)
		return 0;
	size_t at = offset + record->length;
	while (at + 1 < size) {
		if (!data[at] && !data[at + 1])
			return at + 2;
		at++;
	}
	return 0;
}

static const uint8_t *record_for_view(const smbios_record_state *record,
		bool version2, size_t *size)
{
	if (version2 && record->alternate) {
		*size = record->alternate_size;
		return record->alternate;
	}
	*size = record->size;
	return record->data;
}

typedef struct smbios_table_view {
	efi_guid guid;
	uintn_t expected;
	size_t header_size;
	size_t offset;
	size_t payload_offset;
	size_t payload_size;
	size_t count;
	size_t largest;
	bool version2;
	uint8_t header[64];
} smbios_table_view;

static efi_status validate_table_view(efi_domain *domain, smbios_state *state,
		const smbios_table_view *view)
{
	const smbios2_entry *entry2 = (const void *)view->header;
	const smbios3_entry *entry3 = (const void *)view->header;
	size_t size = view->version2 ? entry2->table_length : entry3->maximum_size;
	uint64_t address = view->version2 ? entry2->address : entry3->address;
	unsigned flag = view->version2 ? 1U : 2U;
	size_t used = 0, count = 0, expected = 1;
	uint8_t *payload;
	efi_status status = EFI_ABORTED;

	if (!size || size > 1024U * 1024U || address > UINTN_MAX ||
	    (uintn_t)address > UINTN_MAX - size)
		return EFI_ABORTED;
	payload = malloc(size);
	if (!payload)
		return EFI_OUT_OF_RESOURCES;
	if (mm_copy_from_user(domain->mm, payload, address, size) ||
	    smbios_validate_records(payload, size, &used, &count) ||
	    (view->version2 && (used != size || count != entry2->structures)))
		goto out;
	for (smbios_record_state *record = state->records; record; record = record->next)
		if (record->views & flag)
			expected++;
	if (count != expected)
		goto out;
	for (size_t offset = 0; offset < used;) {
		const efi_smbios_table_header *header = (const void *)(payload + offset);
		size_t end = record_end(payload, used, offset);
		if (!end)
			goto out;
		if (header->type == 127)
			break;
		smbios_record_state *record = state->records;
		while (record && ((efi_smbios_table_header *)record->data)->handle != header->handle)
			record = record->next;
		if (!record || !(record->views & flag))
			goto out;
		size_t record_size;
		const uint8_t *record_data = record_for_view(record, view->version2, &record_size);
		if (record_size != end - offset || memcmp(record_data, payload + offset, record_size))
			goto out;
		offset = end;
	}
	status = EFI_SUCCESS;
out:
	free(payload);
	return status;
}

static efi_status capture_views(efi_domain *domain, smbios_state *state,
		smbios_table_view *views, size_t *view_count)
{
	const efi_guid guids[] = {
		{0xeb9d2d31, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}},
		{0xf2fd1544, 0x9794, 0x4a2c, {0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94}},
	};
	efi_status status = EFI_SUCCESS;

	*view_count = 0;
	mutex_lock_uninterruptible(&domain->lock);
	for (size_t kind = 0; kind < ARRAY_SIZE(guids); kind++) {
		bool found = false;
		for (size_t index = 0; index < domain->configuration_count; index++) {
			if (memcmp(&domain->configuration_guids[index], &guids[kind],
					sizeof(guids[kind])))
				continue;
			found = true;
			if (domain->configuration_addresses[index] != state->configuration[kind]) {
				status = EFI_ABORTED;
				goto done;
			}
			smbios_table_view *view = &views[(*view_count)++];
			view->guid = guids[kind];
			view->expected = domain->configuration_addresses[index];
			view->version2 = kind == 0;
			size_t minimum = view->version2 ? sizeof(smbios2_entry) :
				sizeof(smbios3_entry);
			if (mm_copy_from_user(domain->mm, view->header, view->expected, minimum)) {
				status = EFI_INVALID_PARAMETER;
				goto done;
			}
			view->header_size = view->version2 ?
				((smbios2_entry *)view->header)->length :
				((smbios3_entry *)view->header)->length;
			if (view->header_size < minimum || view->header_size > sizeof(view->header) ||
				mm_copy_from_user(domain->mm, view->header, view->expected,
					view->header_size)) {
				status = EFI_INVALID_PARAMETER;
				goto done;
			}
			if (view->version2) {
				const smbios2_entry *entry = (void *)view->header;
				if (entry->length != view->header_size ||
					memcmp(entry->anchor, "_SM_", 4) ||
					memcmp(entry->intermediate, "_DMI_", 5) ||
					entry_checksum(entry->intermediate, 15))
					status = EFI_INVALID_PARAMETER;
			} else {
				const smbios3_entry *entry = (void *)view->header;
				if (entry->length != view->header_size || entry->reserved ||
					memcmp(entry->anchor, "_SM3_", 5))
					status = EFI_INVALID_PARAMETER;
			}
			if (status != EFI_SUCCESS || entry_checksum(view->header, view->header_size)) {
				status = EFI_INVALID_PARAMETER;
				goto done;
			}
			break;
		}
		if (!found && state->configuration[kind]) {
			status = EFI_ABORTED;
			goto done;
		}
	}
	if (!*view_count)
		status = EFI_NOT_FOUND;
	else {
		for (size_t index = 0; index < *view_count; index++) {
			status = validate_table_view(domain, state, &views[index]);
			if (status != EFI_SUCCESS)
				break;
		}
	}
done:
	mutex_unlock(&domain->lock);
	return status;
}

static efi_status table_size_add(size_t *size, size_t *count, size_t *largest,
		size_t record_size)
{
	if (record_size > 1024U * 1024U - *size)
		return EFI_OUT_OF_RESOURCES;
	*size += record_size;
	(*count)++;
	if (record_size > *largest)
		*largest = record_size;
	return EFI_SUCCESS;
}

static efi_status publish_records(efi_domain *domain, smbios_state *state,
		smbios_record_state *old, smbios_record_state *replacement)
{
	smbios_table_view views[2] = {0};
	efi_guid guids[2];
	uintn_t expected[2], addresses[2];
	size_t view_count = 0, offset = 0;
	bool found = !old, low = false;
	efi_status status = capture_views(domain, state, views, &view_count);
	if (status != EFI_SUCCESS)
		return status;
	for (smbios_record_state *record = state->records; record; record = record->next)
		if (record == old)
			found = true;
	if (!found)
		return EFI_INVALID_PARAMETER;
	for (size_t index = 0; index < view_count; index++) {
		views[index].offset = offset;
		offset += round_up(views[index].header_size, 16);
	}
	for (size_t index = 0; index < view_count; index++) {
		smbios_table_view *view = &views[index];
		unsigned flag = view->version2 ? 1U : 2U;
		view->payload_size = 6;
		view->count = 1;
		view->largest = 6;
		for (smbios_record_state *record = state->records; record; record = record->next) {
			if (record == old || !(record->views & flag))
				continue;
			size_t selected_size;
			(void)record_for_view(record, view->version2, &selected_size);
			status = table_size_add(&view->payload_size, &view->count, &view->largest, selected_size);
			if (status != EFI_SUCCESS)
				return status;
		}
		if (replacement && (replacement->views & flag)) {
			size_t selected_size;
			(void)record_for_view(replacement, view->version2, &selected_size);
			size_t limit = view->version2 ? UINT16_MAX : 1024U * 1024U;
			if (view->payload_size > limit || selected_size > limit - view->payload_size ||
			    (view->version2 && (view->count == UINT16_MAX || selected_size > UINT16_MAX)))
				replacement->views &= ~flag;
			else {
				status = table_size_add(&view->payload_size, &view->count,
					&view->largest, selected_size);
				if (status != EFI_SUCCESS)
					return status;
			}
		}
		if (view->version2) {
			low = true;
			if (view->payload_size > UINT16_MAX || view->count > UINT16_MAX ||
			    view->largest > UINT16_MAX)
				return EFI_OUT_OF_RESOURCES;
		}
		view->payload_offset = offset;
		offset += view->payload_size;
	}
	if (replacement && !replacement->views)
		return old ? EFI_UNSUPPORTED : EFI_OUT_OF_RESOURCES;
	size_t total = offset;
	size_t pages = round_up(total, PAGE_SIZE) / PAGE_SIZE;
	if (pages > SMBIOS_TABLE_PAGES_LIMIT - state->table_pages)
		return EFI_OUT_OF_RESOURCES;
	uint8_t *image = zalloc(total);
	smbios_table_allocation *allocation = zalloc(sizeof(*allocation));
	if (!image || !allocation) {
		free(image);
		free(allocation);
		return EFI_OUT_OF_RESOURCES;
	}
	allocation->pages = pages;
	if (low) {
		allocation->address = UINT32_MAX;
		mutex_lock_uninterruptible(&domain->lock);
		status = efi_allocate_locked(domain, allocate_max_address, efi_acpi_reclaim_memory,
			pages, EFI_ALLOCATION_OWNED, VM_READ | VM_WRITE, &allocation->address);
		mutex_unlock(&domain->lock);
	} else {
		status = efi_domain_allocate_owned(domain, efi_acpi_reclaim_memory, pages,
			VM_READ | VM_WRITE, &allocation->address);
	}
	if (status != EFI_SUCCESS)
		goto done;
	const uint8_t end_marker[] = {127, 4, 0xff, 0xff, 0, 0};
	for (size_t index = 0; index < view_count; index++) {
		smbios_table_view *view = &views[index];
		unsigned flag = view->version2 ? 1U : 2U;
		size_t cursor = view->payload_offset;
		for (smbios_record_state *record = state->records; record; record = record->next) {
			const smbios_record_state *selected = record == old ? replacement : record;
			if (!selected || !(selected->views & flag))
				continue;
			size_t selected_size;
			const uint8_t *selected_data = record_for_view(selected, view->version2, &selected_size);
			memcpy(image + cursor, selected_data, selected_size);
			cursor += selected_size;
		}
		if (!old && replacement && (replacement->views & flag)) {
			memcpy(image + cursor, replacement->data, replacement->size);
			cursor += replacement->size;
		}
		memcpy(image + cursor, end_marker, sizeof(end_marker));
		memcpy(image + view->offset, view->header, view->header_size);
		if (view->version2) {
			smbios2_entry *entry = (void *)(image + view->offset);
			entry->address = allocation->address + view->payload_offset;
			entry->table_length = view->payload_size;
			entry->structures = view->count;
			entry->maximum_record = view->largest;
			entry->intermediate_checksum = 0;
			entry->intermediate_checksum = 0 - entry_checksum(entry->intermediate, 15);
			entry->checksum = 0;
			entry->checksum = 0 - entry_checksum(entry, view->header_size);
		} else {
			smbios3_entry *entry = (void *)(image + view->offset);
			entry->address = allocation->address + view->payload_offset;
			entry->maximum_size = view->payload_size;
			entry->checksum = 0;
			entry->checksum = 0 - entry_checksum(entry, view->header_size);
		}
		guids[index] = view->guid;
		expected[index] = view->expected;
		addresses[index] = allocation->address + view->offset;
	}
	if (mm_copy_to_user(domain->mm, allocation->address, image, total)) {
		status = EFI_DEVICE_ERROR;
		goto release;
	}
	status = efi_configuration_replace_many(domain, guids, expected, addresses, view_count);
	if (status != EFI_SUCCESS)
		goto release;
	allocation->next = state->tables;
	state->tables = allocation;
	state->table_pages += allocation->pages;
	for (size_t index = 0; index < view_count; index++)
		state->configuration[views[index].version2 ? 0 : 1] = addresses[index];
	free(image);
	return EFI_SUCCESS;
release:
	(void)efi_domain_free_owned(domain, allocation->address, allocation->pages);
done:
	free(allocation);
	free(image);
	return status;
}

static efi_status read_guest_record(efi_domain *domain, smbios_state *state,
		uintn_t address, smbios_record_state **output)
{
	const size_t limit = 1024U * 1024U;
	efi_smbios_table_header header;
	uint8_t *data;
	size_t size, available, string_size = 0;
	bool previous_zero = false, terminated = false;
	efi_status status = EFI_INVALID_PARAMETER;

	if (address > UINTN_MAX - limit ||
		mm_copy_from_user(domain->mm, &header, address, sizeof(header)) ||
		header.length < sizeof(header))
		return EFI_INVALID_PARAMETER;
	data = malloc(limit);
	if (!data)
		return EFI_OUT_OF_RESOURCES;
	if (mm_copy_from_user(domain->mm, data, address, header.length) ||
		((efi_smbios_table_header *)data)->length != header.length)
		goto done;
	size = header.length;
	while (size < limit && !terminated) {
		available = MIN(limit - size, PAGE_SIZE - ((address + size) % PAGE_SIZE));
		if (mm_copy_from_user(domain->mm, data + size, address + size, available))
			goto done;
		for (size_t index = 0; index < available; index++) {
			uint8_t byte = data[size++];
			if (!byte) {
				if (previous_zero) {
					terminated = true;
					break;
				}
				previous_zero = true;
				string_size = 0;
			} else {
				if (previous_zero && size == (size_t)header.length + 2)
					goto done;
				previous_zero = false;
				string_size++;
				if ((state->major < 2 || (state->major == 2 && state->minor < 7)) &&
					string_size > 64)
					goto done;
			}
		}
	}
	if (!terminated)
		goto done;
	smbios_record_state *record = zalloc(sizeof(*record) + size);
	if (!record) {
		status = EFI_OUT_OF_RESOURCES;
		goto done;
	}
	record->size = size;
	record->pages = round_up(size, PAGE_SIZE) / PAGE_SIZE;
	memcpy(record->data, data, size);
	*output = record;
	status = EFI_SUCCESS;
done:
	free(data);
	return status;
}

static efi_status add_record(efi_domain *domain, smbios_state *state,
		const uint64_t *args)
{
	efi_smbios_handle requested, assigned;
	smbios_record_state *record = NULL;
	uint8_t *handles;
	efi_status status;
	uint16_t maximum = state->major == 2 && state->minor == 0 ? 0xfffe : 0xfeff;

	if (args[1] > UINTN_MAX || args[2] > UINTN_MAX || args[3] > UINTN_MAX ||
		!efi_provider_user_range(domain->mm, args[2], sizeof(requested), VM_READ | VM_WRITE) ||
		mm_copy_from_user(domain->mm, &requested, args[2], sizeof(requested)))
		return EFI_INVALID_PARAMETER;
	handles = zalloc(8192);
	if (!handles)
		return EFI_OUT_OF_RESOURCES;
	for (smbios_record_state *item = state->records; item; item = item->next) {
		const efi_smbios_table_header *header = (void *)item->data;
		handles[header->handle / 8] |= 1U << (header->handle % 8);
	}
	assigned = requested;
	if (requested == EFI_SMBIOS_HANDLE_PI_RESERVED) {
		unsigned candidate;
		for (candidate = 0; candidate < maximum; candidate++)
			if (!(handles[candidate / 8] & (1U << (candidate % 8))))
				break;
		if (candidate == maximum) {
			status = EFI_OUT_OF_RESOURCES;
			goto done;
		}
		assigned = candidate;
	} else if (requested > maximum) {
		status = EFI_INVALID_PARAMETER;
		goto done;
	} else if (handles[requested / 8] & (1U << (requested % 8))) {
		status = EFI_ALREADY_STARTED;
		goto done;
	}
	status = read_guest_record(domain, state, args[3], &record);
	if (status != EFI_SUCCESS)
		goto done;
	if (state->record_count >= SMBIOS_RECORD_LIMIT ||
		record->pages > SMBIOS_RECORD_PAGES_LIMIT - state->record_pages) {
		status = EFI_OUT_OF_RESOURCES;
		goto done;
	}
	((efi_smbios_table_header *)record->data)->handle = assigned;
	record->producer = args[1];
	record->views = (state->configuration[0] ? 1U : 0U) |
		(state->configuration[1] ? 2U : 0U);
	status = efi_domain_allocate_owned(domain, efi_bs_data, record->pages,
		VM_READ | VM_WRITE, &record->address);
	if (status != EFI_SUCCESS)
		goto done;
	if (mm_copy_to_user(domain->mm, record->address, record->data, record->size) ||
		mm_copy_to_user(domain->mm, args[2], &assigned, sizeof(assigned))) {
		status = EFI_INVALID_PARAMETER;
		goto release;
	}
	status = publish_records(domain, state, NULL, record);
	if (status != EFI_SUCCESS) {
		(void)mm_copy_to_user(domain->mm, args[2], &requested, sizeof(requested));
		goto release;
	}
	smbios_record_state **tail = &state->records;
	while (*tail)
		tail = &(*tail)->next;
	*tail = record;
	state->record_count++;
	state->record_pages += record->pages;
	record = NULL;
	status = EFI_SUCCESS;
	goto done;
release:
	(void)efi_domain_free_owned(domain, record->address, record->pages);
done:
	free(record);
	free(handles);
	return status;
}

static efi_status read_guest_string(efi_domain *domain, smbios_state *state,
		uintn_t address, uint8_t **output, size_t *length)
{
	size_t limit = state->major < 2 || (state->major == 2 && state->minor < 7) ?
		64 : state->major < 3 ? UINT16_MAX : 1024U * 1024U;
	if (address > UINTN_MAX - limit - 1)
		return EFI_INVALID_PARAMETER;
	uint8_t *data = malloc(limit + 1);
	if (!data)
		return EFI_OUT_OF_RESOURCES;
	size_t size = 0;
	while (size <= limit) {
		size_t available = MIN(limit + 1 - size,
			PAGE_SIZE - ((address + size) % PAGE_SIZE));
		if (mm_copy_from_user(domain->mm, data + size, address + size, available)) {
			free(data);
			return EFI_INVALID_PARAMETER;
		}
		for (size_t index = 0; index < available; index++) {
			if (!data[size++]) {
				*output = data;
				*length = size - 1;
				return EFI_SUCCESS;
			}
		}
	}
	free(data);
	return EFI_UNSUPPORTED;
}

static efi_status string_bounds(const uint8_t *data, size_t size, uintn_t number,
		size_t *start, size_t *end)
{
	const efi_smbios_table_header *header = (const void *)data;
	*start = header->length;
	for (uintn_t index = 1; index <= number; index++) {
		if (*start + 1 >= size || (!data[*start] && !data[*start + 1]))
			return EFI_NOT_FOUND;
		*end = *start;
		while (*end < size && data[*end])
			(*end)++;
		if (*end >= size)
			return EFI_INVALID_PARAMETER;
		if (index != number)
			*start = *end + 1;
	}
	return EFI_SUCCESS;
}

static void replace_string(uint8_t *target, const uint8_t *source, size_t size,
		size_t start, size_t end, const uint8_t *string, size_t length)
{
	memcpy(target, source, start);
	memcpy(target + start, string, length);
	memcpy(target + start + length, source + end, size - end);
}

static efi_status update_string(efi_domain *domain, smbios_state *state,
		const uint64_t *args)
{
	efi_smbios_handle handle;
	uintn_t number;
	uint16_t maximum = state->major == 2 && state->minor == 0 ? 0xfffe : 0xfeff;
	if (args[1] > UINTN_MAX || args[2] > UINTN_MAX || args[3] > UINTN_MAX ||
		!efi_provider_user_range(domain->mm, args[1], sizeof(handle), VM_READ) ||
		!efi_provider_user_range(domain->mm, args[2], sizeof(number), VM_READ) ||
		mm_copy_from_user(domain->mm, &handle, args[1], sizeof(handle)) ||
		mm_copy_from_user(domain->mm, &number, args[2], sizeof(number)) ||
		handle > maximum)
		return EFI_INVALID_PARAMETER;
	if (!args[3])
		return EFI_ABORTED;
	if (!number)
		return EFI_NOT_FOUND;
	smbios_record_state **link = &state->records;
	while (*link && ((efi_smbios_table_header *)(*link)->data)->handle != handle)
		link = &(*link)->next;
	if (!*link)
		return EFI_INVALID_PARAMETER;
	smbios_record_state *old = *link;
	size_t start = 0, end = 0, alternate_start = 0, alternate_end = 0;
	efi_status status = string_bounds(old->data, old->size, number, &start, &end);
	if (status != EFI_SUCCESS)
		return status;
	if (old->alternate) {
		status = string_bounds(old->alternate, old->alternate_size, number,
			&alternate_start, &alternate_end);
		if (status != EFI_SUCCESS)
			return status;
	}
	uint8_t *string = NULL;
	size_t length = 0;
	status = read_guest_string(domain, state, args[3], &string, &length);
	if (status != EFI_SUCCESS)
		return status;
	if (!length || length > 1024U * 1024U - (old->size - (end - start)) ||
		(old->alternate && length > 1024U * 1024U -
			(old->alternate_size - (alternate_end - alternate_start)))) {
		free(string);
		return EFI_UNSUPPORTED;
	}
	size_t size = old->size - (end - start) + length;
	smbios_record_state *record = zalloc(sizeof(*record) + size);
	if (!record) {
		free(string);
		return EFI_OUT_OF_RESOURCES;
	}
	record->size = size;
	record->pages = round_up(size, PAGE_SIZE) / PAGE_SIZE;
	if (record->pages > SMBIOS_RECORD_PAGES_LIMIT - (state->record_pages - old->pages)) {
		free(string);
		free(record);
		return EFI_OUT_OF_RESOURCES;
	}
	record->producer = old->producer;
	record->views = old->views;
	if (old->alternate) {
		record->alternate_size = old->alternate_size -
			(alternate_end - alternate_start) + length;
		record->alternate = malloc(record->alternate_size);
		if (!record->alternate) {
			free(string);
			free(record);
			return EFI_OUT_OF_RESOURCES;
		}
		replace_string(record->alternate, old->alternate, old->alternate_size,
			alternate_start, alternate_end, string, length);
	}
	replace_string(record->data, old->data, old->size, start, end, string, length);
	free(string);
	status = efi_domain_allocate_owned(domain, efi_bs_data, record->pages,
		VM_READ | VM_WRITE, &record->address);
	if (status != EFI_SUCCESS)
		goto done;
	if (mm_copy_to_user(domain->mm, record->address, record->data, record->size)) {
		status = EFI_INVALID_PARAMETER;
		goto release;
	}
	status = publish_records(domain, state, old, record);
	if (status != EFI_SUCCESS)
		goto release;
	record->next = old->next;
	*link = record;
	state->record_pages = state->record_pages - old->pages + record->pages;
	(void)efi_domain_free_owned(domain, old->address, old->pages);
	free(old->alternate);
	free(old);
	return EFI_SUCCESS;
release:
	(void)efi_domain_free_owned(domain, record->address, record->pages);
done:
	free(record->alternate);
	free(record);
	return status;
}

static efi_status remove_record(efi_domain *domain, smbios_state *state,
		const uint64_t *args)
{
	uint16_t maximum = state->major == 2 && state->minor == 0 ? 0xfffe : 0xfeff;
	if (args[1] > maximum)
		return EFI_INVALID_PARAMETER;
	smbios_record_state **link = &state->records;
	while (*link && ((efi_smbios_table_header *)(*link)->data)->handle != args[1])
		link = &(*link)->next;
	if (!*link)
		return EFI_INVALID_PARAMETER;
	smbios_record_state *record = *link;
	efi_status status = publish_records(domain, state, record, NULL);
	if (status != EFI_SUCCESS)
		return status;
	*link = record->next;
	state->record_count--;
	state->record_pages -= record->pages;
	(void)efi_domain_free_owned(domain, record->address, record->pages);
	free(record->alternate);
	free(record);
	return EFI_SUCCESS;
}

static efi_status get_next(efi_domain *domain, smbios_state *state,
		const uint64_t *args)
{
	uint16_t current;
	uint8_t type = 0;
	uintn_t record_address;
	if (args[1] > UINTN_MAX || args[3] > UINTN_MAX ||
		!efi_provider_user_range(domain->mm, args[1], sizeof(current),
			VM_READ | VM_WRITE) ||
		!efi_provider_user_range(domain->mm, args[3], sizeof(record_address),
			VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if (mm_copy_from_user(domain->mm, &current, args[1], sizeof(current)))
		return EFI_INVALID_PARAMETER;
	if (args[2]) {
		if (args[2] > UINTN_MAX || !efi_provider_user_range(domain->mm,
				args[2], sizeof(type), VM_READ))
			return EFI_INVALID_PARAMETER;
		if (mm_copy_from_user(domain->mm, &type, args[2], sizeof(type)))
			return EFI_INVALID_PARAMETER;
	}
	bool after = current != EFI_SMBIOS_HANDLE_PI_RESERVED;
	for (smbios_record_state *item = state->records; item; item = item->next) {
		const efi_smbios_table_header *record = (void *)item->data;
		bool type_match = !args[2] || record->type == type;
		bool handle_match = !after || record->handle == current;
		if (after && handle_match) {
			after = false;
			continue;
		}
		if (!after && type_match) {
			uintn_t address = item->address;
			if (args[4] && (args[4] > UINTN_MAX ||
				!efi_provider_user_range(domain->mm, args[4], sizeof(address), VM_WRITE)))
				return EFI_INVALID_PARAMETER;
			if (mm_copy_to_user(domain->mm, args[1], &record->handle,
					sizeof(record->handle)) ||
				mm_copy_to_user(domain->mm, args[3], &address,
					sizeof(address)))
				return EFI_INVALID_PARAMETER;
			if (args[4]) {
				if (mm_copy_to_user(domain->mm, args[4], &item->producer,
						sizeof(item->producer)))
					return EFI_INVALID_PARAMETER;
			}
			return EFI_SUCCESS;
		}
	}
	current = EFI_SMBIOS_HANDLE_PI_RESERVED;
	if (mm_copy_to_user(domain->mm, args[1], &current, sizeof(current)))
		return EFI_INVALID_PARAMETER;
	return EFI_NOT_FOUND;
}

static unsigned smbios_argument_count(unsigned method)
{
	static const uint8_t counts[SMBIOS_METHOD_COUNT] = {4, 4, 2, 5};
	return method < SMBIOS_METHOD_COUNT ? counts[method] : 0;
}

static efi_status invoke_smbios(efi_domain *domain, void *data,
		unsigned method, const uint64_t *args)
{
	smbios_state *state = data;
	if (method >= SMBIOS_METHOD_COUNT || args[0] != state->backing)
		return EFI_INVALID_PARAMETER;
	if (method == SMBIOS_ADD)
		return add_record(domain, state, args);
	if (method == SMBIOS_UPDATE_STRING)
		return update_string(domain, state, args);
	if (method == SMBIOS_REMOVE)
		return remove_record(domain, state, args);
	if (method == SMBIOS_GET_NEXT)
		return get_next(domain, state, args);
	return EFI_UNSUPPORTED;
}

static const efi_provider_ops smbios_provider = {
	.type = EFI_PROVIDER_SMBIOS,
	.create = create_optional_smbios,
	.refresh = refresh_smbios,
	.destroy = destroy_smbios,
	.argument_count = smbios_argument_count,
	.invoke = invoke_smbios,
};

REGISTER_EFI_PROVIDER(smbios_provider);
