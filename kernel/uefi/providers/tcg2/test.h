/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDERS_TCG2_TEST_H
#define KERNEL_UEFI_PROVIDERS_TCG2_TEST_H

#include<stdint.h>

#ifdef CONFIG_SELFTEST
extern void efi_tcg2_test_inject_identity(uint64_t identity);
#endif

#endif
