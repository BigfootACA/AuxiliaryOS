/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "service.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

int auxinstall_parse_install_id(const char *text,
	uint8_t id[AUX_INSTALL_UUID_SIZE])
{
	unsigned output = 0;

	if (!text || !id || strlen(text) != 36)
		return EINVAL;
	for (unsigned index = 0; index < 36; index++) {
		int value;

		if (index == 8 || index == 13 || index == 18 || index == 23) {
			if (text[index] != '-')
				return EINVAL;
			continue;
		}
		value = text[index] >= '0' && text[index] <= '9' ? text[index] - '0' :
			text[index] >= 'a' && text[index] <= 'f' ? text[index] - 'a' + 10 : -1;
		if (value < 0 || output >= AUX_INSTALL_UUID_SIZE * 2U)
			return EINVAL;
		if (!(output & 1))
			id[output / 2] = (uint8_t)(value << 4);
		else
			id[output / 2] |= (uint8_t)value;
		output++;
	}
	return output == 32 ? 0 : EINVAL;
}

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
