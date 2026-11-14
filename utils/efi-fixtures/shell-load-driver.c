// SPDX-License-Identifier: LGPL-3.0-or-later

#include <efi/efi_spec.h>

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

efi_status efi_entry(efi_handle image, efi_system_table *system)
{
	(void)image;
	return system && system->boot_services ? EFI_SUCCESS : EFI_LOAD_ERROR;
}
