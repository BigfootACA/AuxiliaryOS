/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SERIAL_SERDEV_TTY_H
#define KERNEL_DRIVERS_SERIAL_SERDEV_TTY_H
#include<kernel/tty/serial.h>

/* The bridge device's driver; serdev core creates its devices, nothing matches it. */
extern serial_driver serdev_tty_driver;
#endif
