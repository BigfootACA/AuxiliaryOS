/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "service.h"

#include <errno.h>
#include <stdio.h>

int auxinstall_event_install_id(bool have_install_id,
	const uint8_t id[AUX_INSTALL_UUID_SIZE], char *out, size_t capacity)
{
	static const char digits[] = "0123456789abcdef";
	char text[37];
	unsigned output = 0;
	int length;

	if (!out || !capacity || (have_install_id && !id))
		return EINVAL;
	if (!have_install_id) {
		if (capacity < sizeof("null"))
			return EOVERFLOW;
		out[0] = 'n';
		out[1] = 'u';
		out[2] = 'l';
		out[3] = 'l';
		out[4] = 0;
		return 0;
	}
	for (unsigned index = 0; index < AUX_INSTALL_UUID_SIZE; index++) {
		if (index == 4 || index == 6 || index == 8 || index == 10)
			text[output++] = '-';
		text[output++] = digits[id[index] >> 4];
		text[output++] = digits[id[index] & 15];
	}
	text[output] = 0;
	length = snprintf(out, capacity, "\"%s\"", text);
	if (length < 0 || (size_t)length >= capacity)
		return EOVERFLOW;
	return 0;
}
