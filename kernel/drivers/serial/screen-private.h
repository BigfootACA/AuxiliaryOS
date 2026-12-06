/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SERIAL_SCREEN_PRIVATE_H
#define KERNEL_DRIVERS_SERIAL_SCREEN_PRIVATE_H
#ifdef CONFIG_FULL_SELFTEST
extern uintn_t screen_console_test_lock(device*dev,bool*empty);
extern void screen_console_test_unlock(device*dev,uintn_t flags);
#endif
#endif
