/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USB_UAS_TEST_H
#define _USB_UAS_TEST_H

#include<kernel/storage/block.h>
#include<kernel/usb/usb.h>

#ifdef CONFIG_FULL_SELFTEST
int usb_uas_test_target(gendisk*disk,usb_device**device,uint8_t*data_in);
#endif

#endif
