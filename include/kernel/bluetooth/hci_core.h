/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_HCI_CORE_H
#define _KERNEL_BLUETOOTH_HCI_CORE_H
#include<kernel/bluetooth/hci.h>
#include<kernel/core/driver.h>
#include<kernel/core/idr.h>
#include<kernel/core/kref.h>
#include<kernel/core/skbuff.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/radio/rfkill.h>

struct hci_bus;
struct l2cap_conn;
struct hci_mgmt;
struct smp_context;
struct bt_profile;
struct bt_profile_channel;
struct mgmt_job;
struct hci_event_listener{
	list node;
	int(*receive)(void*context,const struct sk_buff*skb);
	void*context;
};
struct hci_dev{
	device dev;
	list node;
	struct kref ref;
	char name[16],path[64];
	int id;
	unsigned instance;
	spinlock lock;
	/* tx_lock also serializes connection lifecycle with transport admission. */
	mutex req_lock,cmd_lock,tx_lock,conn_lock,event_lock;
	list*event_listeners;
	completion cmd_done;
	wait_queue cmd_wait;
	workqueue*rx_wq;
	work_struct rx_work;
	work_struct acl_work;
	struct sk_buff_head rx_q;
	struct sk_buff_head acl_q;
	workqueue*acl_wq;
	struct idr conn_hash;
	struct sk_buff*reply;
	struct hci_event_listener*pending_listener;
	struct hci_bus*bus;
	struct hci_mgmt*mgmt;
	task*mgmt_owner;
	rfkill radio;
	uint16_t pending_opcode;
	uint8_t pending_param0;
	unsigned ncmd;
	uint64_t cmd_seq;
	int cmd_error;
	bool pending,pending_scan,pending_raw;
	bool registered,unregistering,opened,closing,powered,faulted;
	bool reset_on_close,quiescing;
	bool le_capable,br_capable,le_scanning,inquiry;
	bool blocked,connectable,advertising;
	bdaddr_t bdaddr;
	/* Replaces bdaddr when the driver reports a placeholder address. */
	bdaddr_t public_addr;
	bool bdaddr_default;
	/* Written to the controller after reset; the host sets it, as Linux mgmt does. */
	char local_name[HCI_MAX_NAME_LENGTH];
	uint8_t features[8],le_features[8],hci_ver;
	uint16_t manufacturer,acl_mtu,acl_pkts;
	uint16_t le_mtu,le_pkts;
	unsigned acl_sent,le_sent;
	uint64_t rx_packets,tx_packets,malformed,dropped,found_seq;
	uint32_t monitor_drops;
	int(*open)(struct hci_dev*hdev);
	int(*close)(struct hci_dev*hdev);
	int(*setup)(struct hci_dev*hdev);
	int(*set_bdaddr)(struct hci_dev*hdev,const bdaddr_t*bdaddr);
	/* A successful send owns skb; a failed send leaves it to the core. */
	int(*send)(struct hci_dev*hdev,struct sk_buff*skb);
	void(*recv_acl)(struct hci_dev*hdev,struct sk_buff*skb);
	/* Vendor events are delivered to a transport while a command is pending. */
	void(*recv_vendor)(struct hci_dev*hdev,const uint8_t*data,unsigned len);
};

struct hci_conn{
	struct kref ref;
	struct hci_dev*hdev;
	bdaddr_t dst;
	uint16_t handle;
	unsigned sent;
	uint64_t serial;
	uint8_t dst_type,role;
	bool le,closed,encrypted,authenticated,pairing,confirm_pending,passkey_pending;
	uint64_t pair_deadline;
	struct l2cap_conn*l2cap;
	struct smp_context*smp;
	struct bt_profile*profile;
	struct bt_profile_channel*profile_channels[3];
	mutex profile_lock;
	struct mgmt_job*close_job;
	bool require_mitm,security_failed;
};

#define hci_skb_pkt_type(skb) ((skb)->cb[0])
#define hci_skb_bound(skb) ((skb)->cb[1])
static inline void*hci_get_drvdata(struct hci_dev*hdev){return hdev->dev.data;}
static inline void hci_set_drvdata(struct hci_dev*hdev,void*data){hdev->dev.data=data;}
static inline struct sk_buff*bt_skb_alloc(unsigned size,gfp_t flags){
	if(size>UINT_MAX-8)return NULL;
	struct sk_buff*skb=alloc_skb(size+8,flags);
	if(skb)skb_reserve(skb,8);
	return skb;
}

extern struct hci_dev*hci_alloc_dev(void);
extern void hci_free_dev(struct hci_dev*hdev);
extern struct hci_dev*hci_get_first_dev(void);
extern void hci_put_dev(struct hci_dev*hdev);
extern int hci_event_subscribe(struct hci_dev*hdev,struct hci_event_listener*listener);
extern void hci_event_unsubscribe(struct hci_dev*hdev,struct hci_event_listener*listener);
extern void hci_event_publish(struct hci_dev*hdev,const struct sk_buff*skb);
extern int hci_register_dev(struct hci_dev*hdev);
extern int hci_unregister_dev(struct hci_dev*hdev);
extern int hci_set_powered(struct hci_dev*hdev,bool powered);
extern int hci_set_connectable(struct hci_dev*hdev,bool enabled);
extern int hci_start_discovery_sync(struct hci_dev*hdev);
extern int hci_stop_discovery_sync(struct hci_dev*hdev);
extern int hci_recv_frame(struct hci_dev*hdev,struct sk_buff*skb);
extern int hci_send_frame(struct hci_dev*hdev,struct sk_buff*skb);
extern int hci_cmd_sync(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct sk_buff**reply);
extern int hci_cmd_sync_raw(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct hci_event_listener*listener);
extern int hci_conn_cmd_sync(struct hci_conn*conn,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct sk_buff**reply);
/* Unacknowledged setup segments; the caller holds req_lock for the download. */
extern int hci_cmd_send(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param);
extern void hci_cmd_cancel(struct hci_dev*hdev,int error);
extern int hci_reset_close_sync(struct hci_dev*hdev);
extern void hci_event_packet(struct hci_dev*hdev,struct sk_buff*skb);
extern void hci_cmd_complete(struct hci_dev*hdev,uint16_t opcode,unsigned ncmd,
	const uint8_t*data,unsigned len,const struct sk_buff*event);
extern int hci_status_errno(uint8_t status);
extern int hci_init_sync(struct hci_dev*hdev);
extern int hci_apply_public_addr_sync(struct hci_dev*hdev);
extern int hci_set_public_addr(struct hci_dev*hdev,const bdaddr_t*addr);
extern int hci_apply_local_name_sync(struct hci_dev*hdev);
extern int hci_set_local_name(struct hci_dev*hdev,const char*name);
/* Sends the LE advertising data: flags and as much of the local name as fits. */
extern int hci_adv_data_sync(struct hci_dev*hdev);
extern int hci_conn_complete(struct hci_dev*hdev,uint16_t handle,const bdaddr_t*dst,bool le);
extern int hci_conn_complete_ext(struct hci_dev*hdev,uint16_t handle,const bdaddr_t*dst,bool le,uint8_t type,uint8_t role);
extern struct hci_conn*hci_conn_lookup_handle(struct hci_dev*hdev,uint16_t handle);
extern void hci_conn_put(struct hci_conn*conn);
extern void hci_conn_del(struct hci_dev*hdev,uint16_t handle);
extern void hci_conn_hash_flush(struct hci_dev*hdev);
extern int hci_bus_register(struct hci_dev*hdev);
extern void hci_bus_unregister(struct hci_dev*hdev);
extern void hci_bus_disable(struct hci_dev*hdev);
extern int hci_bus_update(struct hci_dev*hdev);
extern void hci_device_found(struct hci_dev*hdev,const bdaddr_t*addr,uint8_t addr_type,bool le,
	int rssi,uint32_t dev_class,const uint8_t*data,unsigned length);
extern void hci_monitor_packet(struct hci_dev*hdev,const struct sk_buff*skb,bool incoming);
extern void ba2str(const bdaddr_t*addr,char*text);
extern bool str2ba(const char*text,bdaddr_t*addr);
#endif
