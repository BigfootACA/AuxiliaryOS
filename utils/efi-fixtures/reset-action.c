/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <efi/efi_spec.h>
#include <efi/protocols/reset_notification.h>

static efi_system_table *table;

static void efiapi callback(efi_reset_type type, efi_status status, uintn_t size, void *data)
{
	const char16 *text = data;
	if (type != RESET_SHUTDOWN || status != EFI_SUCCESS || size != 2 * sizeof(*text) || !text ||
	    text[0] != 'X' || text[1]) {
		(void)table->con_stdout->output_string(table->con_stdout,
						       L"RESET CALLBACK BAD\r\n");
		return;
	}
	(void)table->con_stdout->output_string(table->con_stdout, L"RESET CALLBACK OK\r\n");
}

efi_status efi_entry(efi_handle image, efi_system_table *system)
{
	(void)image;
	const efi_guid guid = EFI_RESET_NOTIFICATION_PROTOCOL_GUID;
	efi_reset_notification_protocol *protocol = NULL;
	if (!system || !system->boot_services || !system->runtime_services || !system->con_stdout)
		return EFI_LOAD_ERROR;
	table = system;
	if (system->boot_services->locate_proto(&guid, NULL, (void **)&protocol) != EFI_SUCCESS ||
	    !protocol || protocol->register_reset_notify(protocol, callback) != EFI_SUCCESS)
		return EFI_PROTOCOL_ERROR;
	char16 data[] = L"X";
	(void)system->con_stdout->output_string(system->con_stdout, L"RESET REQUEST\r\n");
	system->runtime_services->reset_system(RESET_SHUTDOWN, EFI_SUCCESS, sizeof(data), data);
	return EFI_DEVICE_ERROR;
}

void *memcpy(void *destination, const void *source, size_t size)
{
	volatile uint8_t *out = destination;
	const uint8_t *in = source;
	for (size_t i = 0; i < size; i++)
		out[i] = in[i];
	return destination;
}

void *memset(void *destination, int value, size_t size)
{
	volatile uint8_t *out = destination;
	for (size_t i = 0; i < size; i++)
		out[i] = (uint8_t)value;
	return destination;
}
