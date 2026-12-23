/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SERIAL_SCREEN_PRIVATE_H
#define KERNEL_DRIVERS_SERIAL_SCREEN_PRIVATE_H
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>

/* Paint the lines slot would print, or reason when the log is unreadable. */
extern int screen_panic_draw(screen*scr,font*f,uint16_t scale,log_backend**slot,const char*reason);
#ifdef CONFIG_FULL_SELFTEST
extern uintn_t screen_console_test_lock(device*dev,bool*empty);
extern void screen_console_test_unlock(device*dev,uintn_t flags);
#endif
#endif
