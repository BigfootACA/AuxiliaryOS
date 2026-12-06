/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../service.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;
static unsigned failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall events: %s\n", name);
	}
}

int main(void)
{
	static const uint8_t id[AUX_INSTALL_UUID_SIZE] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};
	static const uint8_t null_bytes[] = { 'n', 'u', 'l', 'l' };
	static const uint8_t uuid_bytes[] =
		"\"00112233-4455-6677-8899-aabbccddeeff\"";
	char value[39];

	check(!auxinstall_event_install_id(false, NULL, value, sizeof(value)) &&
		!memcmp(value, null_bytes, sizeof(null_bytes)) &&
		value[sizeof(null_bytes)] == '\0',
		"unknown transaction uses raw JSON null bytes");
	check(auxinstall_event_install_id(false, NULL, value, sizeof("nul")) == EOVERFLOW,
		"null field checks capacity");
	check(!auxinstall_event_install_id(true, id, value, sizeof(value)) &&
		!memcmp(value, uuid_bytes, sizeof(uuid_bytes) - 1) &&
		value[sizeof(uuid_bytes) - 1] == '\0',
		"known transaction uses raw quoted UUID bytes");
	check(auxinstall_event_install_id(true, id, value, 38) == EOVERFLOW,
		"UUID field checks capacity");
	printf("auxinstall events: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
