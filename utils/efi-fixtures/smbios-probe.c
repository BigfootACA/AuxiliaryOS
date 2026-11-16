/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <efi/efi_spec.h>
#include <efi/protocols/smbios.h>

void *memcpy(void *destination, const void *source, size_t size)
{
	volatile uint8_t *out = destination;
	const uint8_t *in = source;

	for (size_t index = 0; index < size; index++)
		out[index] = in[index];
	return destination;
}

void *memset(void *destination, int value, size_t size)
{
	volatile uint8_t *out = destination;

	for (size_t index = 0; index < size; index++)
		out[index] = (uint8_t)value;
	return destination;
}

efi_status efi_entry(efi_handle image, efi_system_table *system)
{
	const efi_guid guid = EFI_SMBIOS_PROTOCOL_GUID;
	struct {
		efi_smbios_table_header header;
		char strings[5];
	} record = { .header = { .type = 0x80, .length = 4 }, .strings = "old" };
	efi_smbios_protocol *protocol = NULL;
	efi_smbios_table_header *found = NULL;
	efi_smbios_handle assigned = EFI_SMBIOS_HANDLE_PI_RESERVED;
	efi_smbios_handle cursor = EFI_SMBIOS_HANDLE_PI_RESERVED;
	uintn_t string_number = 1, producer = 0;
	char replacement[] = "new";

	(void)image;
	if (!system || !system->boot_services || !system->con_stdout)
		return EFI_LOAD_ERROR;
	if (system->boot_services->locate_proto(&guid, NULL, (void **)&protocol) != EFI_SUCCESS ||
	    !protocol || !protocol->add || !protocol->update_string ||
	    !protocol->remove || !protocol->get_next)
		return EFI_NOT_FOUND;
	if (protocol->add(protocol, 0, &assigned, &record.header) != EFI_SUCCESS ||
	    assigned == EFI_SMBIOS_HANDLE_PI_RESERVED)
		return EFI_DEVICE_ERROR;
	if (protocol->update_string(protocol, &assigned, &string_number, replacement) != EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	for (;;) {
		efi_status status = protocol->get_next(protocol, &cursor, NULL, &found, &producer);

		if (status != EFI_SUCCESS || !found)
			return EFI_NOT_FOUND;
		if (cursor == assigned)
			break;
	}
	const char *text = (const char *)found + found->length;

	if (found->handle != assigned || found->type != 0x80 || producer ||
	    text[0] != 'n' || text[1] != 'e' || text[2] != 'w' || text[3] || text[4])
		return EFI_COMPROMISED_DATA;
	if (protocol->remove(protocol, assigned) != EFI_SUCCESS ||
	    protocol->remove(protocol, assigned) != EFI_INVALID_PARAMETER)
		return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,
		L"EFI SMBIOS native protocol probe passed\r\n");
}
