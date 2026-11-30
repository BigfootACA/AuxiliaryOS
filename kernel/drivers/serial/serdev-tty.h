/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SERIAL_SERDEV_TTY_H
#define KERNEL_DRIVERS_SERIAL_SERDEV_TTY_H
#include<stdbool.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/serdev.h>

/* The bridge device's driver; serdev core creates its devices, nothing matches it. */
extern serial_driver serdev_tty_driver;

/* Serdev core's side of a bridge device, all under the controller's bridge_lock. */
extern void serdev_tty_set_controller(device*dev,struct serdev_controller*c);
extern void serdev_tty_set_port(device*dev,bool registered);
extern bool serdev_tty_has_port(device*dev);
extern struct serdev_device*serdev_tty_client(device*dev);
/* Takes the client back from the device, for serdev core to release. */
extern struct serdev_device*serdev_tty_take_client(device*dev);
#endif
