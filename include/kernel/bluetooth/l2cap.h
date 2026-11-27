/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_L2CAP_H
#define _KERNEL_BLUETOOTH_L2CAP_H
#include<kernel/bluetooth/hci_core.h>

#define L2CAP_CID_SIGNALING 1U
#define L2CAP_CID_ATT 4U
#define L2CAP_CID_LE_SIGNALING 5U
#define L2CAP_CID_SMP 6U
#define L2CAP_DEFAULT_MTU 672U
#define L2CAP_MAX_MTU 4096U
#define L2CAP_PSM_SDP 1U
#define L2CAP_PSM_HIDP_CTRL 0x11U
#define L2CAP_PSM_HIDP_INTR 0x13U
#define L2CAP_PSM_AVDTP 0x19U

enum l2cap_state{L2CAP_CONNECTING,L2CAP_CONFIG,L2CAP_CONNECTED,L2CAP_CLOSED};
struct l2cap_chan;
struct l2cap_conn;
struct l2cap_ops{
	int(*accept)(struct l2cap_chan*chan);
	void(*recv)(struct l2cap_chan*chan,struct sk_buff*skb);
	void(*state_change)(struct l2cap_chan*chan,int error);
	void(*release)(struct l2cap_chan*chan);
};

struct l2cap_chan{
	struct kref ref;
	struct l2cap_chan*next;
	struct hci_conn*hcon;
	const struct l2cap_ops*ops;
	void*data;
	uint16_t psm,scid,dcid,imtu,omtu;
	uint8_t ident,config_ident;
	enum l2cap_state state;
	bool local_config,remote_config,listed;
};

struct l2cap_conn{
	mutex lock;
	struct l2cap_chan*channels;
	struct sk_buff*rx_skb;
	unsigned rx_len,count;
	uint8_t ident;
	bool closed;
	struct{uint16_t psm;const struct l2cap_ops*ops;void*data;}listeners[4];
	void(*incoming)(struct hci_conn*conn,uint16_t psm);
	void(*fixed_recv)(struct hci_conn*conn,uint16_t cid,struct sk_buff*skb);
};

extern int l2cap_conn_add(struct hci_conn*conn);
extern void l2cap_conn_del(struct hci_conn*conn);
extern void l2cap_conn_free(struct hci_conn*conn);
extern void l2cap_recv_acldata(struct hci_conn*conn,struct sk_buff*skb);
extern int l2cap_send(struct hci_conn*conn,uint16_t cid,const void*data,unsigned len);
extern struct l2cap_chan*l2cap_chan_connect(struct hci_conn*conn,uint16_t psm,
	const struct l2cap_ops*ops,void*data);
#ifdef CONFIG_FULL_SELFTEST
extern void l2cap_chan_test_fail_next_connect(int error);
#endif
extern int l2cap_chan_send(struct l2cap_chan*chan,const void*data,unsigned len);
extern int l2cap_chan_close(struct l2cap_chan*chan);
extern void l2cap_chan_put(struct l2cap_chan*chan);
extern int l2cap_chan_listen(struct hci_conn*conn,uint16_t psm,const struct l2cap_ops*ops,void*data);
extern void l2cap_chan_unlisten(struct hci_conn*conn,void*data);
extern int hci_send_acl(struct hci_conn*conn,const void*data,unsigned len);
extern void hci_acl_tx_init(struct hci_dev*hdev);
extern void hci_acl_tx_flush(struct hci_dev*hdev);
extern void hci_acl_completed(struct hci_dev*hdev,const uint8_t*data,unsigned len);
extern void hci_acl_conn_del(struct hci_conn*conn);
#endif
