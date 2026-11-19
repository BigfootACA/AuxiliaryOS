/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USER_BOOTCTRL_H
#define _USER_BOOTCTRL_H
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gpt.h>
#define BOOTCTRL_SLOT_COUNT 2U
#define BOOTCTRL_SLOT_ACTIVE (UINT64_C(1)<<50)
#define BOOTCTRL_SLOT_RETRY (UINT64_C(7)<<51)
#define BOOTCTRL_SLOT_SUCCESSFUL (UINT64_C(1)<<54)
#define BOOTCTRL_SLOT_UNBOOTABLE (UINT64_C(1)<<55)
#define BOOTCTRL_SLOT_PRIORITY (UINT64_C(3)<<48)
typedef struct bootctrl_slot_info { unsigned slot; bool present,active,successful,unbootable; unsigned priority,retry; uint64_t attributes; } bootctrl_slot_info;
extern int bootctrl_get_current_slot(const char*cmdline);
extern const char*bootctrl_slot_suffix(unsigned slot);
extern size_t bootctrl_slot_count(void);
extern int bootctrl_get_slot_info(const gpt_entry*entry,unsigned slot,bootctrl_slot_info*info);
#endif
