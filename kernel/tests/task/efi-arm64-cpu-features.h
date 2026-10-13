/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_EFI_ARM64_CPU_FEATURES_H
#define KERNEL_TESTS_EFI_ARM64_CPU_FEATURES_H

#include<stdint.h>
#include<stdbool.h>

struct efi_execution;
typedef bool(*efi_arm64_feature_check)(bool success,const char*description);

extern void efi_arm64_cpu_features_test(struct efi_execution*image,uintn_t code,efi_arm64_feature_check check);

#endif
