/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <install/protected-partition.h>
#include "fastboot.h"

bool fastboot_partition_protected(const char *name)
{
	return name && install_protected_partition_name_matches(name,
							 strlen(name));
}

bool fastboot_partition_allowed(const char *name, const char *const *allowlist,
				size_t count)
{
	/* A manifest may explicitly authorize a partition, but never a protected one. */
	if (!name || fastboot_partition_protected(name))
		return false;
	for (size_t i = 0; i < count; i++)
		if (allowlist[i] && install_protected_partition_name_equal(
		    name, strlen(name), allowlist[i]))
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
