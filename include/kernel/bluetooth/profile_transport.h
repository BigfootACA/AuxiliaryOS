/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_PROFILE_TRANSPORT_H
#define _KERNEL_BLUETOOTH_PROFILE_TRANSPORT_H
#include<kernel/bluetooth/hci_core.h>
#include<kernel/ipc/ipcbus.h>

enum bt_profile_channel_kind{
	BT_PROFILE_CHANNEL_SDP,
	BT_PROFILE_CHANNEL_SIGNAL,
	BT_PROFILE_CHANNEL_MEDIA,
	BT_PROFILE_CHANNEL_COUNT,
};

struct file;

/* A bounded packet transport shared by future Bluetooth profiles. */
extern int bt_profile_channel_open(struct hci_conn*conn,
	enum bt_profile_channel_kind kind,ipcbus_kcall*owner,struct file**out);
extern int bt_profile_channel_mtu(struct file*file,uint16_t*imtu,uint16_t*omtu);
extern void bt_profile_channel_close(struct hci_conn*conn,int error);
extern void bt_profile_channel_security_lost(struct hci_conn*conn,int error);
extern unsigned bt_profile_channel_count(struct hci_conn*conn);

#ifdef CONFIG_FULL_SELFTEST
extern void bt_profile_channel_test_set_hook(void(*hook)(struct hci_conn*conn));
extern unsigned bt_profile_channel_test_live(void);
extern unsigned bt_profile_channel_test_releases(void);
extern unsigned bt_profile_channel_test_bad_put(void);
extern void bt_profile_channel_test_reap(void);
extern void bt_profile_channel_test_clear_owner(struct file*file);
#endif

#endif
