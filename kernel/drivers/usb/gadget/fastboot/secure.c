/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "fastboot.h"

static bool name_equal(const char *name, const char *entry)
{
	while (*name && *entry) {
		char left = *name++, right = *entry++;
		if (left >= 'A' && left <= 'Z') left += 'a' - 'A';
		if (right >= 'A' && right <= 'Z') right += 'a' - 'A';
		if (left != right)
			return false;
	}
	return !*name && !*entry;
}

bool fastboot_partition_protected(const char *name)
{
	static const char *const denied[] = {
		"rpmb", "persist", "persist_a", "persist_b", "modem", "modem_a",
		"modem_b", "modemst1", "modemst2", "fsg", "fsg_a", "fsg_b",
		"keymaster", "keymaster_a", "keymaster_b", "tee", "tee_a",
		"tee_b", "trustzone", "tz", "tz_a", "tz_b", "abl", "xbl",
		"xbl_config", "devcfg", "hyp", "hyp_a", "hyp_b", NULL
	};
	for (const char *const *entry = denied; *entry; entry++)
		if (name_equal(name, *entry))
			return true;
	return false;
}

bool fastboot_partition_allowed(const char *name, const char *const *allowlist,
				size_t count)
{
	/* A manifest may explicitly authorize a partition, but never a protected one. */
	if (!name || fastboot_partition_protected(name))
		return false;
	for (size_t i = 0; i < count; i++)
		if (allowlist[i] && name_equal(name, allowlist[i]))
			return true;
	return false;
}

bool fastboot_guid_denied(const uint8_t *guid, const uint8_t *denied,
			  size_t count)
{
	if (!guid)
		return true;
	if (!count)
		return false;
	if (!denied)
		return true;
	for (size_t i = 0; i < count; i++)
		if (!memcmp(guid, denied + i * 16U, 16U))
			return true;
	return false;
}
