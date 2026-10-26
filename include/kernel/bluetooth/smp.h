/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_SMP_H
#define _KERNEL_BLUETOOTH_SMP_H
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/crypto.h>

struct bt_key{
	bdaddr_t addr;
	uint8_t addr_type,key[16],rand[8],irk[16];
	uint16_t ediv;
	uint8_t size,type;
	bool le,authenticated,sc,has_irk;
};

enum smp_phase{SMP_IDLE,SMP_WAIT_RSP,SMP_WAIT_PUBLIC,SMP_WAIT_CONFIRM,SMP_WAIT_RANDOM,
	SMP_WAIT_USER,SMP_WAIT_DHKEY,SMP_WAIT_ENCRYPT,SMP_WAIT_KEYS,SMP_DONE,SMP_FAILED};
enum smp_method{SMP_JUST_WORKS,SMP_JUST_CONFIRM,SMP_PASSKEY_INPUT,SMP_PASSKEY_DISPLAY,SMP_NUMERIC,SMP_OVERLAP};

struct smp_context{
	enum smp_phase phase;
	enum smp_method method;
	struct bt_ecc*ecc;
	struct bt_key key;
	uint8_t preq[7],pres[7],local_pk[64],remote_pk[64],dhkey[32],mackey[16];
	uint8_t local_rand[16],remote_rand[16],remote_confirm[16],tk[16];
	unsigned round,passkey;
	uint64_t deadline;
	bool sc,mitm,passkey_mode,confirmed,encrypted,got_key,got_master,got_ident;
	bool got_confirm,got_dhkey;
	uint8_t peer_check[16];
};

extern int smp_pair(struct hci_conn*conn,bool mitm);
extern int smp_auth_method(struct smp_context*s,uint8_t local,uint8_t remote,bool initiator);
extern int smp_user_reply(struct hci_conn*conn,bool accept,uint32_t passkey);
extern void smp_recv(struct hci_conn*conn,struct sk_buff*skb);
extern void smp_encrypt_change(struct hci_conn*conn,bool enabled,int error);
extern void smp_cancel(struct hci_conn*conn,int error);
extern void smp_free(struct smp_context*ctx);
extern int smp_send(struct hci_conn*conn,uint8_t code,const void*data,unsigned len);
extern int smp_peripheral_recv(struct hci_conn*conn,const uint8_t*data,unsigned len);
extern int smp_peripheral_reply(struct hci_conn*conn,bool accept);
extern int smp_peripheral_encrypted(struct hci_conn*conn);
extern int hci_mgmt_init(struct hci_dev*hdev);
extern void hci_mgmt_disable(struct hci_dev*hdev);
extern void hci_mgmt_cleanup(struct hci_dev*hdev);
extern void hci_mgmt_flush(struct hci_dev*hdev);
extern void hci_mgmt_event(struct hci_dev*hdev,uint8_t event,const uint8_t*data,unsigned len);
extern void hci_mgmt_fixed(struct hci_conn*conn,uint16_t cid,struct sk_buff*skb);
extern void hci_mgmt_acl(struct hci_dev*hdev,struct sk_buff*skb);
extern int hci_conn_call(struct hci_conn*conn,int(*fn)(struct hci_conn*,void*),void*data);
extern int hci_mgmt_conn_init(struct hci_conn*conn);
extern void hci_mgmt_conn_free(struct hci_conn*conn);
extern void hci_mgmt_link(struct hci_conn*conn,bool connected);
extern void hci_mgmt_notify(struct hci_conn*conn,const char*event,int error,unsigned value);
extern void hci_mgmt_new_key(struct hci_conn*conn,const struct bt_key*key);
extern int hci_le_start_encrypt(struct hci_conn*conn,const struct bt_key*key);
#endif
