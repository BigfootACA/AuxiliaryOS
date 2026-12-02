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
extern const char *board_serial_from_storage(void);

/*
 * Hardware identities for installer binding: the SoC serial (Qualcomm
 * SMEM socinfo, decimal) and the root storage unit serial (SCSI VPD page
 * 0x80 text). Each keeps its first valid proposal; NULL until proposed.
 */
extern void board_soc_serial_propose(const char*source,const char*serial);
extern const char*board_soc_serial(void);
extern void board_unit_serial_propose(const char*source,const char*serial);
extern const char*board_unit_serial(void);

/*
 * androidboot.serialno when the bootloader passed one, else the proposed
 * serial, else NULL. The returned string stays valid.
 */
extern const char*board_serial(void);

/* androidboot.slot_suffix ("_a", "_b"), or "" when the bootloader passed none. */
extern const char*board_slot_suffix(void);

#endif
