/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/profile_transport.h>

static void acl_work(work_struct*work){
	struct hci_dev*hdev=container_of(work,struct hci_dev,acl_work);
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
		bool active=hdev->powered&&!hdev->closing&&!hdev->unregistering&&!hdev->faulted;
		spinlock_unlock_irqrestore(&hdev->lock,flags);
		if(!active)return;
		struct sk_buff*skb=skb_dequeue(&hdev->acl_q);
		if(!skb)return;
		struct hci_conn*conn=hci_conn_lookup_handle(hdev,bt_get_le16(skb->data)&0x0fff);
		if(!conn){kfree_skb(skb);continue;}
		uint64_t serial;
		memcpy(&serial,skb->cb+8,sizeof(serial));
		if(serial!=conn->serial){hci_conn_put(conn);kfree_skb(skb);continue;}
		flags=spinlock_lock_irqsave(&hdev->lock);
		bool separate=conn->le&&hdev->le_pkts;
		unsigned*sent=separate?&hdev->le_sent:&hdev->acl_sent;
		unsigned limit=separate?hdev->le_pkts:hdev->acl_pkts;
		bool closed=conn->closed;
		bool ready=!closed&&*sent<limit;
		if(ready){(*sent)++;conn->sent++;}
		spinlock_unlock_irqrestore(&hdev->lock,flags);
		if(closed)kfree_skb(skb);
		else if(!ready){
			skb_queue_head(&hdev->acl_q,skb);
			hci_conn_put(conn);
			return;
		}else{
			if(hci_send_frame(hdev,skb)){
				flags=spinlock_lock_irqsave(&hdev->lock);
				if(conn->sent){conn->sent--;*sent-=MIN(*sent,1U);}
				bool closed=conn->closed||hdev->closing;
				if(!closed)hdev->faulted=true;
				spinlock_unlock_irqrestore(&hdev->lock,flags);
				hci_conn_put(conn);
				if(!closed)return;
				continue;
			}
		}
		hci_conn_put(conn);
	}
}

void hci_acl_tx_init(struct hci_dev*hdev){
	skb_queue_head_init(&hdev->acl_q);
	INIT_WORK(&hdev->acl_work,acl_work);
}

void hci_acl_tx_flush(struct hci_dev*hdev){
	cancel_work_sync(&hdev->acl_work);
	skb_queue_purge(&hdev->acl_q);
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	hdev->acl_sent=hdev->le_sent=0;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
}

int hci_send_acl(struct hci_conn*conn,const void*data,unsigned len){
	if(!conn||!data||len<4||len>L2CAP_MAX_MTU+4)return EINVAL;
	struct hci_dev*hdev=conn->hdev;
	struct sk_buff_head fragments;
	skb_queue_head_init(&fragments);
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	unsigned mtu=conn->le&&hdev->le_pkts?hdev->le_mtu:hdev->acl_mtu;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(!mtu||mtu>HCI_MAX_ACL_SIZE)return EMSGSIZE;
	for(unsigned offset=0;offset<len;){
		unsigned size=MIN(mtu,len-offset);
		struct sk_buff*skb=bt_skb_alloc(size+4,GFP_KERNEL);
		if(!skb){skb_queue_purge(&fragments);return ENOMEM;}
		hci_skb_pkt_type(skb)=HCI_ACLDATA_PKT;
		memcpy(skb->cb+8,&conn->serial,sizeof(conn->serial));
		uint8_t*p=skb_put(skb,4);
		bt_put_le16(p,conn->handle|(offset?0x1000U:0x2000U));
		bt_put_le16(p+2,size);
		skb_put_data(skb,(const uint8_t*)data+offset,size);
		__skb_queue_tail(&fragments,skb);
		offset+=size;
	}
	int r=0;
	flags=spinlock_lock_irqsave(&hdev->lock);
	if(!hdev->powered||hdev->closing||hdev->unregistering||conn->closed)r=ENOTCONN;
	else{
		uintn_t qflags=spinlock_lock_irqsave(&hdev->acl_q.lock);
		if(hdev->acl_q.qlen+fragments.qlen>128)r=ENOBUFS;
		else{
			struct sk_buff*skb;
			while((skb=__skb_dequeue(&fragments)))__skb_queue_tail(&hdev->acl_q,skb);
		}
		spinlock_unlock_irqrestore(&hdev->acl_q.lock,qflags);
		if(!r)queue_work(hdev->acl_wq,&hdev->acl_work);
	}
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	skb_queue_purge(&fragments);
	return r;
}

void hci_acl_completed(struct hci_dev*hdev,const uint8_t*data,unsigned len){
	if(!len||len!=1U+data[0]*4U){__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);return;}
	for(unsigned i=0;i<data[0];i++){
		uint16_t handle=bt_get_le16(data+1+i*4),count=bt_get_le16(data+3+i*4);
		struct hci_conn*conn=hci_conn_lookup_handle(hdev,handle);
		if(!conn)continue;
		uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
		if(count>conn->sent)hdev->malformed++;
		count=MIN(count,conn->sent);
		conn->sent-=count;
		unsigned*sent=conn->le&&hdev->le_pkts?&hdev->le_sent:&hdev->acl_sent;
		*sent-=MIN(*sent,count);
		spinlock_unlock_irqrestore(&hdev->lock,flags);
		hci_conn_put(conn);
	}
	queue_work(hdev->acl_wq,&hdev->acl_work);
}

void hci_acl_conn_del(struct hci_conn*conn){
	struct hci_dev*hdev=conn->hdev;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	conn->closed=true;
	wait_queue_wake_all(&hdev->cmd_wait);
	unsigned*sent=conn->le&&hdev->le_pkts?&hdev->le_sent:&hdev->acl_sent;
	*sent-=MIN(*sent,conn->sent);
	conn->sent=0;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	bt_profile_channel_close(conn,ENOTCONN);
}
