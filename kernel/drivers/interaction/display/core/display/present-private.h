/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DISPLAY_PRESENT_PRIVATE_H
#define KERNEL_DISPLAY_PRESENT_PRIVATE_H

#include<kernel/interaction/display/display-present.h>

extern void display_present_destroy(display_device*display);
extern int display_present_stop(display_device*display);

#endif
