/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_UEFI_EXECUTION_HANDOFF_RESULTS_H
#define KERNEL_UEFI_EXECUTION_HANDOFF_RESULTS_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/core/device-handoff.h>

/*
 * The handoff results, as a volatile Runtime variable the next OS can read:
 * name AuxHandoffResults, vendor {e0ca458e-dbce-44c8-8993-f4e61d3a001a},
 * attributes BS|RT. Little-endian, version 2:
 *   +0 u32 magic "AXHR"   +4 u16 version (2)
 *   +6 u8 count: entries in use (at most DEVICE_HANDOFF_RESULT_MAX)
 *   +7 u8 dropped: reports under further names that did not fit (saturates
 *      at 255); non-zero means the table is incomplete
 * then DEVICE_HANDOFF_RESULT_MAX entries of 32 bytes, unused ones all zero:
 *   +0 char name[24] (NUL padded)   +24 u8 attempted
 *   +25 u8 truncated: 1 if the reported name was longer than 23 bytes
 *   +26 2 bytes zero   +28 s32 rc (an errno, 0 = success)
 * Version 1 had a u16 count at +6 and no dropped or truncated fields.
 */
#define EFI_HANDOFF_RESULTS_MAGIC UINT32_C(0x52485841)
#define EFI_HANDOFF_RESULTS_ENTRY 32U
#define EFI_HANDOFF_RESULTS_SIZE (8U+DEVICE_HANDOFF_RESULT_MAX*EFI_HANDOFF_RESULTS_ENTRY)

struct efi_retained_runtime;
extern const efi_guid efi_handoff_results_guid;
extern const char16 efi_handoff_results_name[];
/* Before the Runtime snapshot: clear the results and create the variable at full size. */
extern efi_status efi_handoff_results_reserve(efi_domain*domain);
/* After the device stops: write the results into the retained copy in place, without allocating. */
extern efi_status efi_handoff_results_publish(struct efi_retained_runtime*runtime);
extern size_t efi_handoff_results_encode(uint8_t*out,size_t size);

#endif
