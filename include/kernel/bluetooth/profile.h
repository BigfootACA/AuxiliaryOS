/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_PROFILE_H
#define _KERNEL_BLUETOOTH_PROFILE_H
#include<kernel/bluetooth/l2cap.h>

struct bt_profile;
/* Protocol callbacks and teardown run on the HCI management queue. */
extern int bt_profile_connect(struct hci_conn*conn);
extern void bt_profile_incoming(struct hci_conn*conn,uint16_t psm);
extern void bt_profile_recv(struct hci_conn*conn,struct sk_buff*skb);
extern void bt_profile_close(struct hci_conn*conn);
extern bool bt_profile_ready(struct hci_conn*conn);
extern void bt_profile_timeout(struct hci_conn*conn,uint64_t now);
extern void bt_profile_flush(struct hci_conn*conn);
extern int bt_sdp_hid_descriptor(const uint8_t*data,unsigned len,const uint8_t**descriptor,unsigned*size);
#endif
