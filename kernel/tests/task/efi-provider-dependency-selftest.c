/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-provider-dependency-test"
#include "../../uefi/providers/provider-private.h"
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

static int provider_dependency_selftest(void)
{
	uint64_t upper_bit = UINT64_C(1) << 40;
	efi_provider_dependency dependencies = (efi_provider_dependency)upper_bit;
	if ((uint64_t)dependencies != upper_bit) {
		log_error("FAIL: EFI provider dependency mask loses provider IDs above 31");
		return EIO;
	}
	log_info("EFI provider dependency self test done: 1 passed, 0 failed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(efi_provider_dependency, "efi-provider-dependency",
			 "EFI provider dependency mask", provider_dependency_selftest,
			 SELFTEST_EXPLICIT);
