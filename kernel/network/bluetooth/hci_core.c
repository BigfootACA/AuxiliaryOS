/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<kernel/bluetooth/hci_core.h>
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/core/of-tree.h>
#include<stdio.h>

static DEFINE_IDA(hci_ids);
static unsigned next_instance;
static list*hci_devices;
static mutex hci_devices_lock=mutex_initiator("hci-devices");

static int set_block(rfkill*radio,bool blocked){
	struct hci_dev*hdev=radio->private;
	bool old=__atomic_exchange_n(&hdev->blocked,blocked,__ATOMIC_ACQ_REL);
	int r=hdev->registered?hci_set_powered(hdev,!blocked):0;
	if(r)__atomic_store_n(&hdev->blocked,old,__ATOMIC_RELEASE);
	hci_bus_update(hdev);
	return r;
}

static const rfkill_ops radio_ops={.set_block=set_block};

void ba2str(const bdaddr_t*addr,char*text){
	snprintf(text,18,"%02X:%02X:%02X:%02X:%02X:%02X",
		addr->b[5],addr->b[4],addr->b[3],addr->b[2],addr->b[1],addr->b[0]);
}

static int hex_digit(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

bool str2ba(const char*text,bdaddr_t*addr){
	bdaddr_t parsed;
	if(!text||!addr||strlen(text)!=17)return false;
	for(unsigned i=0;i<6;i++){
		int high=hex_digit(text[i*3]);
		int low=hex_digit(text[i*3+1]);
		if(high<0||low<0)return false;
		if(i<5&&text[i*3+2]!=':')return false;
		parsed.b[5-i]=(uint8_t)(high<<4|low);
	}
	*addr=parsed;
	return true;
}

int hci_set_public_addr(struct hci_dev*hdev,const bdaddr_t*addr){
	static const bdaddr_t none;
	if(!hdev||!addr||!memcmp(addr,&none,sizeof(none)))return EINVAL;
	int r=mutex_lock(&hdev->req_lock);
	if(r)return r;
	hdev->public_addr=*addr;
	if(hdev->powered)r=hci_apply_public_addr_sync(hdev);
	if(!r)r=hci_bus_update(hdev);
	mutex_unlock(&hdev->req_lock);
	return r;
}

int hci_set_local_name(struct hci_dev*hdev,const char*name){
	size_t length;
	int r;
	if(!hdev||!name)return EINVAL;
	length=strlen(name);
	if(!length||length>=HCI_MAX_NAME_LENGTH)return EINVAL;
	if((r=mutex_lock(&hdev->req_lock)))return r;
	strlcpy(hdev->local_name,name,sizeof(hdev->local_name));
	if(hdev->powered)r=hci_apply_local_name_sync(hdev);
	if(!r&&hdev->powered&&hdev->advertising)r=hci_adv_data_sync(hdev);
	mutex_unlock(&hdev->req_lock);
	return r;
}

/* Like Linux, an all-zero local-bd-address is a slot the bootloader left unfilled. */
static void public_addr_property(struct hci_dev*hdev){
	#if defined(HAVE_of_node)
	static const bdaddr_t none;
	int length=0;
	const void*value;
	if(!hdev->dev.parent)return;
	value=of_get_property(&hdev->dev.parent->of,"local-bd-address",&length);
	if(!value||length!=(int)sizeof(bdaddr_t)||!memcmp(value,&none,sizeof(none)))return;
	memcpy(&hdev->public_addr,value,sizeof(bdaddr_t));
	#else
	(void)hdev;
	#endif
}

static void rx_work(work_struct*work){
	struct hci_dev*hdev=container_of(work,struct hci_dev,rx_work);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&hdev->rx_q))){
		uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
		bool active=hdev->opened&&!hdev->closing;
		bool powered=hdev->powered;
		spinlock_unlock_irqrestore(&hdev->lock,flags);
		if(active){
			hci_monitor_packet(hdev,skb,true);
			if(hci_skb_pkt_type(skb)==HCI_EVENT_PKT)hci_event_packet(hdev,skb);
			else if(skb->len<4||bt_get_le16(skb->data+2)!=skb->len-4)
				__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);
			else if(powered&&hdev->recv_acl){hdev->recv_acl(hdev,skb);continue;}
		}
		kfree_skb(skb);
	}
}

struct hci_dev*hci_alloc_dev(void){
	struct hci_dev*hdev=zalloc(sizeof(*hdev));
	if(!hdev)return NULL;
	kref_init(&hdev->ref);
	hdev->id=-1;
	hdev->node=(list){0};
	spinlock_init(&hdev->lock);
	spinlock_init(&hdev->dev.lock);
	spinlock_init(&hdev->dev.tx_lock);
	mutex_init(&hdev->req_lock,"hci-request");
	mutex_init(&hdev->cmd_lock,"hci-command");
	mutex_init(&hdev->tx_lock,"hci-transmit");
	mutex_init(&hdev->conn_lock,"hci-connection");
	mutex_init(&hdev->event_lock,"hci-events");
	completion_init(&hdev->cmd_done,"hci-command");
	hdev->cmd_wait=(wait_queue)wait_queue_initiator("hci-credit");
	skb_queue_head_init(&hdev->rx_q);
	hci_acl_tx_init(hdev);
	hdev->recv_acl=hci_mgmt_acl;
	idr_init(&hdev->conn_hash);
	INIT_WORK(&hdev->rx_work,rx_work);
	return hdev;
}

static void hci_release(struct kref*ref){
	struct hci_dev*hdev=container_of(ref,struct hci_dev,ref);
	assert(!hdev->registered&&!hdev->opened&&!hdev->rx_wq&&!hdev->acl_wq);
	free(hdev);
}

void hci_free_dev(struct hci_dev*hdev){if(hdev)kref_put(&hdev->ref,hci_release);}

int hci_register_dev(struct hci_dev*hdev){
	int r;
	if(!hdev||!hdev->send||hdev->registered)return EINVAL;
	public_addr_property(hdev);
	r=ida_alloc(&hci_ids,GFP_KERNEL);
	if(r<0)return -r;
	hdev->id=r;
	hdev->instance=__atomic_add_fetch(&next_instance,1,__ATOMIC_RELAXED);
	if(!hdev->instance)
		hdev->instance=__atomic_add_fetch(&next_instance,1,__ATOMIC_RELAXED);
	snprintf(hdev->name,sizeof(hdev->name),"hci%d",hdev->id);
	strlcpy(hdev->dev.id,hdev->name,sizeof(hdev->dev.id));
	snprintf(hdev->path,sizeof(hdev->path),"/kernel/bluetooth/%s",hdev->name);
	hdev->rx_wq=alloc_ordered_workqueue(hdev->name,0);
	if(!hdev->rx_wq){r=ENOMEM;goto fail;}
	hdev->acl_wq=alloc_ordered_workqueue("hci-acl",0);
	if(!hdev->acl_wq){r=ENOMEM;goto queues;}
	if((r=hci_bus_register(hdev)))goto queues;
	hdev->radio=(rfkill){.name=hdev->name,.dev=&hdev->dev,.type=RFKILL_TYPE_BLUETOOTH,.ops=&radio_ops,.private=hdev};
	if((r=rfkill_register(&hdev->radio))){hci_bus_unregister(hdev);goto queues;}
	hdev->registered=true;
	mutex_lock_uninterruptible(&hci_devices_lock);
	list_obj_add(&hci_devices,&hdev->node);
	mutex_unlock(&hci_devices_lock);
	return 0;
queues:
	if(hdev->acl_wq)destroy_workqueue(hdev->acl_wq);
	destroy_workqueue(hdev->rx_wq);
	hdev->rx_wq=hdev->acl_wq=NULL;
fail:
	ida_free(&hci_ids,hdev->id);
	hdev->id=-1;
	return r;
}

int hci_send_frame(struct hci_dev*hdev,struct sk_buff*skb){
	if(!hdev||!skb){kfree_skb(skb);return EINVAL;}
	int r=mutex_lock(&hdev->tx_lock);
	if(r){kfree_skb(skb);return r;}
	struct hci_conn*conn=NULL;
	bool valid=true;
	bool acl=hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT;
	if(acl||(hci_skb_pkt_type(skb)==HCI_COMMAND_PKT&&hci_skb_bound(skb))){
		uint64_t serial;
		memcpy(&serial,skb->cb+8,sizeof(serial));
		uint16_t handle=acl?0xffff:bt_get_le16(skb->cb+2);
		if(acl&&skb->len>=4)handle=bt_get_le16(skb->data)&0x0fff;
		conn=hci_conn_lookup_handle(hdev,handle);
		valid=conn&&conn->serial==serial;
	}
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	if(conn&&conn->closed)valid=false;
	bool shutdown=hci_skb_pkt_type(skb)==HCI_COMMAND_PKT&&skb->len>=3&&bt_get_le16(skb->data)==HCI_OP_RESET;
	bool active=valid&&hdev->opened&&!hdev->closing&&(!hdev->quiescing||shutdown)&&!hdev->unregistering&&!hdev->faulted;
	if(active)hdev->tx_packets++;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	r=valid?ENODEV:ENOTCONN;
	if(active){hci_monitor_packet(hdev,skb,false);r=hdev->send(hdev,skb);}
	if(r)kfree_skb(skb);
	hci_conn_put(conn);
	mutex_unlock(&hdev->tx_lock);
	return r;
}

int hci_recv_frame(struct hci_dev*hdev,struct sk_buff*skb){
	int r=0;
	if(!hdev||!skb){kfree_skb(skb);return EINVAL;}
	uint8_t type=hci_skb_pkt_type(skb);
	if(type!=HCI_EVENT_PKT&&type!=HCI_ACLDATA_PKT){kfree_skb(skb);return EPROTO;}
	if(skb->len>(type==HCI_EVENT_PKT?257U:HCI_MAX_ACL_SIZE+4U)){kfree_skb(skb);return EMSGSIZE;}
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	if(!hdev->opened||hdev->closing||hdev->unregistering)r=ENODEV;
	else{
		uintn_t qflags=spinlock_lock_irqsave(&hdev->rx_q.lock);
		if(hdev->rx_q.qlen>=128)r=ENOBUFS;
		else __skb_queue_tail(&hdev->rx_q,skb);
		spinlock_unlock_irqrestore(&hdev->rx_q.lock,qflags);
	}
	if(r)hdev->dropped++;
	else hdev->rx_packets++;
	if(!r)queue_work(hdev->rx_wq,&hdev->rx_work);
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(r)kfree_skb(skb);
	return r;
}

static int close_dev(struct hci_dev*hdev){
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool reset=hdev->reset_on_close&&hdev->powered&&!hdev->faulted&&!hdev->unregistering;
	hdev->quiescing=true;
	hdev->powered=false;
	hdev->le_scanning=hdev->inquiry=false;
	hdev->connectable=hdev->advertising=false;
	bool opened=hdev->opened;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	hci_cmd_cancel(hdev,ENODEV);
	hci_mgmt_flush(hdev);
	hci_acl_tx_flush(hdev);
	/* Drain controller events before discarding the transport's partial frame. */
	if(reset){
		flags=spinlock_lock_irqsave(&hdev->lock);hdev->ncmd=1;spinlock_unlock_irqrestore(&hdev->lock,flags);
		(void)hci_reset_close_sync(hdev);
	}
	flags=spinlock_lock_irqsave(&hdev->lock);hdev->closing=true;spinlock_unlock_irqrestore(&hdev->lock,flags);
	int r=mutex_lock(&hdev->cmd_lock);
	if(r)return r;
	r=mutex_lock(&hdev->tx_lock);
	if(r){mutex_unlock(&hdev->cmd_lock);return r;}
	r=opened&&hdev->close?hdev->close(hdev):0;
	mutex_unlock(&hdev->tx_lock);
	mutex_unlock(&hdev->cmd_lock);
	flush_work(&hdev->rx_work);
	skb_queue_purge(&hdev->rx_q);
	hci_conn_hash_flush(hdev);
	hci_mgmt_flush(hdev);
	if(!r){
		flags=spinlock_lock_irqsave(&hdev->lock);
		hdev->opened=false;
		hdev->closing=false;
		hdev->quiescing=false;
		hdev->faulted=false;
		spinlock_unlock_irqrestore(&hdev->lock,flags);
	}
	hci_bus_update(hdev);
	return r;
}

int hci_set_powered(struct hci_dev*hdev,bool powered){
	if(!hdev)return EINVAL;
	int r=mutex_lock(&hdev->req_lock);
	if(r)return r;
	if(!hdev->registered||hdev->unregistering){r=ENODEV;goto done;}
	if(powered&&__atomic_load_n(&hdev->blocked,__ATOMIC_ACQUIRE)){r=ERFKILL;goto done;}
	if(!powered){r=close_dev(hdev);goto done;}
	if(hdev->powered){r=hci_bus_update(hdev);goto done;}
	if(hdev->opened||hdev->closing){r=EBUSY;goto done;}
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	hdev->opened=true;
	hdev->ncmd=1;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(hdev->open&&(r=hdev->open(hdev)))goto fail;
	if(hdev->setup&&(r=hdev->setup(hdev)))goto fail;
	if((r=hci_init_sync(hdev)))goto fail;
	flags=spinlock_lock_irqsave(&hdev->lock);
	hdev->powered=true;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	r=hci_bus_update(hdev);
	goto done;
fail:
	{
		int undo=close_dev(hdev);
		if(undo)r=undo;
	}
done:
	mutex_unlock(&hdev->req_lock);
	return r;
}

static int stop_discovery(struct hci_dev*hdev){
	int r;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool le=hdev->le_scanning,inquiry=hdev->inquiry;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(le){
		uint8_t scan[]={0,0};
		if((r=hci_cmd_sync(hdev,HCI_OP_LE_SET_SCAN_ENABLE,2,scan,HCI_INIT_TIMEOUT,NULL)))return r;
	}
	if(inquiry){
		r=hci_cmd_sync(hdev,HCI_OP_INQUIRY_CANCEL,0,NULL,HCI_INIT_TIMEOUT,NULL);
		flags=spinlock_lock_irqsave(&hdev->lock);
		inquiry=hdev->inquiry;
		spinlock_unlock_irqrestore(&hdev->lock,flags);
		if(r&&(r!=EBUSY||inquiry))return r;
	}
	return hci_bus_update(hdev);
}

int hci_start_discovery_sync(struct hci_dev*hdev){
	if(!hdev)return EINVAL;
	int r=mutex_lock(&hdev->req_lock);
	if(r)return r;
	if(!hdev->powered||hdev->unregistering){r=ENETDOWN;goto done;}
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool active=hdev->le_scanning||hdev->inquiry;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(active){r=EALREADY;goto done;}
	if(hdev->le_capable){
		uint8_t param[]={1,0x10,0,0x10,0,0,0},enable[]={1,0};
		if((r=hci_cmd_sync(hdev,HCI_OP_LE_SET_SCAN_PARAM,sizeof(param),param,HCI_INIT_TIMEOUT,NULL)))goto done;
		if((r=hci_cmd_sync(hdev,HCI_OP_LE_SET_SCAN_ENABLE,2,enable,HCI_INIT_TIMEOUT,NULL)))goto done;
	}
	if(hdev->br_capable){
		uint8_t inquiry[]={0x33,0x8b,0x9e,8,0};
		if((r=hci_cmd_sync(hdev,HCI_OP_INQUIRY,sizeof(inquiry),inquiry,HCI_INIT_TIMEOUT,NULL))){
			(void)stop_discovery(hdev);
			goto done;
		}
	}
	r=hdev->le_capable||hdev->br_capable?0:ENOTSUP;
done:
	mutex_unlock(&hdev->req_lock);
	return r;
}

int hci_stop_discovery_sync(struct hci_dev*hdev){
	if(!hdev)return EINVAL;
	int r=mutex_lock(&hdev->req_lock);
	if(r)return r;
	r=hdev->powered&&!hdev->unregistering?stop_discovery(hdev):ENETDOWN;
	mutex_unlock(&hdev->req_lock);
	return r;
}

int hci_unregister_dev(struct hci_dev*hdev){
	int r;
	if(!hdev||!hdev->registered)return EINVAL;
	if(hdev->radio.registered&&(r=rfkill_unregister(&hdev->radio)))return r;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	hdev->unregistering=true;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	hci_cmd_cancel(hdev,ENODEV);
	hci_bus_disable(hdev);
	if((r=mutex_lock(&hdev->req_lock)))return r;
	r=close_dev(hdev);
	mutex_unlock(&hdev->req_lock);
	if(r)return r;
	hci_bus_unregister(hdev);
	mutex_lock_uninterruptible(&hci_devices_lock);
	list_obj_strip(&hci_devices,&hdev->node);
	mutex_unlock(&hci_devices_lock);
	destroy_workqueue(hdev->rx_wq);
	destroy_workqueue(hdev->acl_wq);
	hdev->rx_wq=NULL;
	hdev->acl_wq=NULL;
	idr_destroy(&hdev->conn_hash);
	ida_free(&hci_ids,hdev->id);
	hdev->id=-1;
	hdev->registered=false;
	return 0;
}

struct hci_dev*hci_get_first_dev(void){
	struct hci_dev*hdev=NULL;
	mutex_lock_uninterruptible(&hci_devices_lock);
	for(list*node=hci_devices;node;node=node->next){
		container_val(candidate,node,struct hci_dev,node);
		uintn_t flags=spinlock_lock_irqsave(&candidate->lock);
		bool available=!candidate->unregistering&&kref_get_unless_zero(&candidate->ref);
		spinlock_unlock_irqrestore(&candidate->lock,flags);
		if(!available)continue;
		hdev=candidate;
		break;
	}
	mutex_unlock(&hci_devices_lock);
	return hdev;
}

void hci_put_dev(struct hci_dev*hdev){hci_free_dev(hdev);}

int hci_event_subscribe(struct hci_dev*hdev,struct hci_event_listener*listener){
	if(!hdev||!listener||!listener->receive)return EINVAL;
	mutex_lock_uninterruptible(&hdev->event_lock);
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool unavailable=hdev->unregistering;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(!unavailable)list_obj_add(&hdev->event_listeners,&listener->node);
	mutex_unlock(&hdev->event_lock);
	return unavailable?ENODEV:0;
}

void hci_event_unsubscribe(struct hci_dev*hdev,struct hci_event_listener*listener){
	mutex_lock_uninterruptible(&hdev->event_lock);
	list_obj_strip(&hdev->event_listeners,&listener->node);
	mutex_unlock(&hdev->event_lock);
}

void hci_event_publish(struct hci_dev*hdev,const struct sk_buff*skb){
	mutex_lock_uninterruptible(&hdev->event_lock);
	for(list*node=hdev->event_listeners;node;node=node->next){
		container_val(listener,node,struct hci_event_listener,node);
		(void)listener->receive(listener->context,skb);
	}
	mutex_unlock(&hdev->event_lock);
}
