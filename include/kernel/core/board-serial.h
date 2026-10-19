/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The device serial number, as Qualcomm ABL's BoardSerialNum() derives it,
 * so the serial a USB host sees matches the one fastboot reported.
 */

#ifndef _KERNEL_BOARD_SERIAL_H
#define _KERNEL_BOARD_SERIAL_H

#include<stddef.h>

#define BOARD_SERIAL_MAX 64U

/*
 * A root storage driver proposes the serial it derives (UFS: CRC32 of the
 * device's serial-number string descriptor). The first proposal is kept.
 */
extern void board_serial_propose(const char*source,const char*serial);

/*
 * androidboot.serialno when the bootloader passed one, else the proposed
 * serial, else NULL. The returned string stays valid.
 */
extern const char*board_serial(void);

/* androidboot.slot_suffix ("_a", "_b"), or "" when the bootloader passed none. */
extern const char*board_slot_suffix(void);

#endif
