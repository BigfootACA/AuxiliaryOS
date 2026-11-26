/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USB_UAS_TEST_H
#define _USB_UAS_TEST_H

#include<kernel/storage/block.h>
#include<kernel/usb/usb.h>

#ifdef CONFIG_FULL_SELFTEST
int usb_uas_test_target(gendisk*disk,usb_device**device,uint8_t*data_in);
void usb_uas_test_status_delay(gendisk*disk,bool enable);
bool usb_uas_test_malformed_status(gendisk*disk,bool enable);
bool usb_uas_test_status_timeout_seen(gendisk*disk);
bool usb_uas_test_malformed_recovered(gendisk*disk);
void usb_uas_test_late_status(gendisk*disk,bool enable);
bool usb_uas_test_late_status_recovered(gendisk*disk);
bool usb_uas_test_late_status_wait_entered(gendisk*disk,unsigned timeout_ms);
bool usb_uas_test_quarantine_held(gendisk*disk);
void usb_uas_test_late_status_release(gendisk*disk);
bool usb_uas_test_tmf_lun(gendisk*disk,unsigned lun);
bool usb_uas_test_tmf_started(gendisk*disk);
bool usb_uas_test_tmf_hold(gendisk*disk,bool enable);
bool usb_uas_test_tmf_wait_entered(gendisk*disk,unsigned timeout_ms);
void usb_uas_test_tmf_release(gendisk*disk);
bool usb_uas_test_reset_lock_safe(gendisk*disk);
bool usb_uas_test_ready_iu(gendisk*disk,bool enable);
bool usb_uas_test_ready_iu_nonterminal(gendisk*disk);
int usb_uas_test_reset_completion_cleanup(gendisk*disk);
bool usb_uas_test_tmf_isolated(gendisk*disk);
bool usb_uas_test_tag_wrap_setup(gendisk*disk);
#endif

#endif
