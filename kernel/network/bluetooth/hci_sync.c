/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<kernel/bluetooth/hci_core.h>
#include<kernel/time/timer.h>
#include<string.h>

int hci_status_errno(uint8_t status){
	switch(status){
		case 0:return 0;
		case 0x01:case 0x11:return ENOTSUP;
		case 0x05:return EACCES;
		case 0x0c:return EBUSY;
		case 0x0d:return ENOSPC;
		case 0x12:return EINVAL;
		default:return EIO;
	}
}

static struct sk_buff*command_skb(uint16_t opcode,unsigned plen,const void*param){
	if(plen>255||(plen&&!param)){errno=EINVAL;return NULL;}
	struct sk_buff*skb=bt_skb_alloc(plen+3,GFP_KERNEL);
	if(!skb)return NULL;
	uint8_t*header=skb_put(skb,3);
	bt_put_le16(header,opcode);
	header[2]=plen;
	if(plen)skb_put_data(skb,param,plen);
	hci_skb_pkt_type(skb)=HCI_COMMAND_PKT;
	hci_skb_bound(skb)=0;
	return skb;
}

void hci_cmd_cancel(struct hci_dev*hdev,int error){
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	if(hdev->pending){
		hdev->pending=false;
		hdev->cmd_error=error;
		complete(&hdev->cmd_done);
	}
	wait_queue_wake_all(&hdev->cmd_wait);
	spinlock_unlock_irqrestore(&hdev->lock,flags);
}

void hci_cmd_complete(struct hci_dev*hdev,uint16_t opcode,unsigned ncmd,
	const uint8_t*data,unsigned len,const struct sk_buff*event){
	struct sk_buff*reply=NULL;
	struct hci_event_listener*target=NULL;
	bool matched=false,discovery=false;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool pending=hdev->pending&&hdev->pending_opcode==opcode;
	bool raw=pending&&hdev->pending_raw;
	uint64_t seq=hdev->cmd_seq;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(pending&&!raw&&len){
		reply=bt_skb_alloc(len,GFP_KERNEL);
		if(reply)skb_put_data(reply,data,len);
	}
	mutex_lock_uninterruptible(&hdev->event_lock);
	flags=spinlock_lock_irqsave(&hdev->lock);
	hdev->ncmd=ncmd;
	if(pending&&hdev->pending&&hdev->pending_opcode==opcode&&hdev->cmd_seq==seq){
		matched=true;
		target=hdev->pending_listener;
		hdev->reply=reply;
		reply=NULL;
		int controller_error=len?hci_status_errno(data[0]):EPROTO;
		hdev->cmd_error=!len?EPROTO:!raw&&!hdev->reply?ENOMEM:raw?0:controller_error;
		if(!controller_error){
			if(opcode==HCI_OP_LE_SET_SCAN_ENABLE){hdev->le_scanning=hdev->pending_scan;discovery=true;}
			if(opcode==HCI_OP_INQUIRY){hdev->inquiry=true;discovery=true;}
			if(opcode==HCI_OP_INQUIRY_CANCEL){hdev->inquiry=false;discovery=true;}
		}
		hdev->pending=false;
	}
	wait_queue_wake_all(&hdev->cmd_wait);
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(matched&&raw){
		int error=ENODEV;
		for(list*node=hdev->event_listeners;node;node=node->next){
			container_val(listener,node,struct hci_event_listener,node);
			if(listener!=target)continue;
			error=listener->receive(listener->context,event);
			break;
		}
		flags=spinlock_lock_irqsave(&hdev->lock);
		if(hdev->cmd_seq==seq&&error)hdev->cmd_error=error;
		spinlock_unlock_irqrestore(&hdev->lock,flags);
	}
	mutex_unlock(&hdev->event_lock);
	if(discovery)hci_bus_update(hdev);
	if(matched){
		flags=spinlock_lock_irqsave(&hdev->lock);
		if(hdev->cmd_seq==seq)complete(&hdev->cmd_done);
		spinlock_unlock_irqrestore(&hdev->lock,flags);
	}
	kfree_skb(reply);
}

static int cmd_sync(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct sk_buff**out,bool shutdown,struct hci_event_listener*listener,struct hci_conn*conn){
	struct sk_buff*skb=command_skb(opcode,plen,param);
	uint64_t start=timer_read_milliseconds();
	int r;
	if(out)*out=NULL;
	if(!skb)return errno?:ENOMEM;
	if(!hdev||!timeout_ms){kfree_skb(skb);return EINVAL;}
	if(conn){
		hci_skb_bound(skb)=1;bt_put_le16(skb->cb+2,conn->handle);
		memcpy(skb->cb+8,&conn->serial,sizeof(conn->serial));
	}
	if((r=mutex_lock(&hdev->cmd_lock))){kfree_skb(skb);return r;}
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	while(!hdev->ncmd&&hdev->opened&&!hdev->closing&&(!hdev->quiescing||shutdown)&&!hdev->unregistering&&!hdev->faulted&&(!conn||!conn->closed)){
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(elapsed>=timeout_ms){r=ETIMEDOUT;goto unlock;}
		r=wait_queue_wait_guarded_irqsave_timeout(&hdev->cmd_wait,&hdev->lock,&flags,timeout_ms-elapsed);
		if(r)goto unlock;
	}
	if(!hdev->opened||hdev->closing||(hdev->quiescing&&!shutdown)||hdev->unregistering){r=ENODEV;goto unlock;}
	if(conn&&conn->closed){r=ENOTCONN;goto unlock;}
	if(hdev->faulted){r=EIO;goto unlock;}
	completion_reinit(&hdev->cmd_done);
	hdev->cmd_seq++;
	hdev->pending=true;
	hdev->pending_raw=listener!=NULL;
	hdev->pending_listener=listener;
	hdev->pending_opcode=opcode;
	hdev->pending_param0=plen&&param?((const uint8_t*)param)[0]:0;
	hdev->pending_scan=opcode==HCI_OP_LE_SET_SCAN_ENABLE&&plen&&((const uint8_t*)param)[0];
	hdev->cmd_error=0;
	hdev->reply=NULL;
	hdev->ncmd--;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	r=hci_send_frame(hdev,skb);
	skb=NULL;
	bool send_failed=r!=0;
	if(!r)r=wait_for_completion_timeout(&hdev->cmd_done,timeout_ms);
	flags=spinlock_lock_irqsave(&hdev->lock);
	if(!r)r=hdev->cmd_error;
	if(send_failed){if(conn&&r==ENOTCONN)hdev->ncmd++;else hdev->faulted=true;}
	if(!r&&conn&&conn->closed&&opcode!=HCI_OP_DISCONNECT)r=ENOTCONN;
	hdev->pending=false;
	if(!r&&out){*out=hdev->reply;hdev->reply=NULL;}
	kfree_skb(hdev->reply);
	hdev->reply=NULL;
unlock:
	if(r==ETIMEDOUT||r==EINTR||r==EPROTO)hdev->faulted=true;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	mutex_unlock(&hdev->cmd_lock);
	kfree_skb(skb);
	return r;
}

int hci_cmd_sync(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct sk_buff**out){
	return cmd_sync(hdev,opcode,plen,param,timeout_ms,out,false,NULL,NULL);
}

int hci_cmd_sync_raw(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct hci_event_listener*listener){
	if(!listener)return EINVAL;
	return cmd_sync(hdev,opcode,plen,param,timeout_ms,NULL,false,listener,NULL);
}

int hci_conn_cmd_sync(struct hci_conn*conn,uint16_t opcode,unsigned plen,const void*param,
	uint64_t timeout_ms,struct sk_buff**out){
	if(!conn)return EINVAL;
	return cmd_sync(conn->hdev,opcode,plen,param,timeout_ms,out,false,NULL,conn);
}

int hci_reset_close_sync(struct hci_dev*hdev){
	return cmd_sync(hdev,HCI_OP_RESET,0,NULL,HCI_INIT_TIMEOUT,NULL,true,NULL,NULL);
}

int hci_cmd_send(struct hci_dev*hdev,uint16_t opcode,unsigned plen,const void*param){
	if(!hdev)return EINVAL;
	struct sk_buff*skb=command_skb(opcode,plen,param);
	int r;
	if(!skb)return errno?:ENOMEM;
	if((r=mutex_lock(&hdev->cmd_lock))){kfree_skb(skb);return r;}
	r=hci_send_frame(hdev,skb);
	if(r){
		uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
		hdev->faulted=true;
		spinlock_unlock_irqrestore(&hdev->lock,flags);
	}
	mutex_unlock(&hdev->cmd_lock);
	return r;
}

static int read_reply(struct hci_dev*hdev,uint16_t opcode,unsigned size,struct sk_buff**skb){
	int r=hci_cmd_sync(hdev,opcode,0,NULL,HCI_INIT_TIMEOUT,skb);
	if(!r&&(*skb)->len!=size){kfree_skb(*skb);*skb=NULL;return EPROTO;}
	return r;
}

int hci_apply_public_addr_sync(struct hci_dev*hdev){
	static const bdaddr_t none;
	struct sk_buff*skb=NULL;
	if(!hdev->bdaddr_default||!memcmp(&hdev->public_addr,&none,sizeof(none)))return 0;
	if(!memcmp(&hdev->bdaddr,&hdev->public_addr,sizeof(bdaddr_t)))return 0;
	if(!hdev->set_bdaddr)return EOPNOTSUPP;
	int r=hdev->set_bdaddr(hdev,&hdev->public_addr);
	if(r)return r;
	if((r=read_reply(hdev,HCI_OP_READ_BD_ADDR,7,&skb)))return r;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	memcpy(&hdev->bdaddr,skb->data+1,6);
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	kfree_skb(skb);
	if(memcmp(&hdev->bdaddr,&hdev->public_addr,sizeof(bdaddr_t)))return EIO;
	return 0;
}

int hci_apply_local_name_sync(struct hci_dev*hdev){
	uint8_t name[HCI_MAX_NAME_LENGTH]={0};
	if(!hdev->br_capable||!hdev->local_name[0])return 0;
	strncpy((char*)name,hdev->local_name,sizeof(name));
	return hci_cmd_sync(hdev,HCI_OP_WRITE_LOCAL_NAME,sizeof(name),name,HCI_INIT_TIMEOUT,NULL);
}

int hci_init_sync(struct hci_dev*hdev){
	struct sk_buff*skb=NULL;
	uint8_t mask[8];
	int r=hci_cmd_sync(hdev,HCI_OP_RESET,0,NULL,HCI_INIT_TIMEOUT,NULL);
	if(r)return r;
	if((r=read_reply(hdev,HCI_OP_READ_LOCAL_VERSION,9,&skb)))return r;
	hdev->hci_ver=skb->data[1];
	hdev->manufacturer=bt_get_le16(skb->data+5);
	kfree_skb(skb);
	if((r=read_reply(hdev,HCI_OP_READ_LOCAL_FEATURES,9,&skb)))return r;
	memcpy(hdev->features,skb->data+1,8);
	hdev->le_capable=hdev->features[4]&0x40;
	hdev->br_capable=!(hdev->features[4]&0x20);
	kfree_skb(skb);
	if((r=read_reply(hdev,HCI_OP_READ_BD_ADDR,7,&skb)))return r;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	memcpy(&hdev->bdaddr,skb->data+1,6);
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	kfree_skb(skb);
	/* A controller left on its placeholder address still works. */
	if((r=hci_apply_public_addr_sync(hdev)))
		dev_warn(&hdev->dev,"cannot set the public address: %s",strerror(r));
	if((r=read_reply(hdev,HCI_OP_READ_BUFFER_SIZE,8,&skb)))return r;
	hdev->acl_mtu=bt_get_le16(skb->data+1);
	hdev->acl_pkts=bt_get_le16(skb->data+4);
	hdev->le_mtu=hdev->le_pkts=0;
	kfree_skb(skb);
	bt_put_le64(mask,BIT(0)|BIT(1)|BIT(2)|BIT(3)|BIT(4)|BIT(5)|BIT(7)|BIT(13)|BIT(14)|BIT(15)|BIT(18)|
		BIT(21)|BIT(22)|BIT(23)|BIT(33)|BIT(46)|BIT(47)|BIT(48)|BIT(49)|BIT(50)|BIT(51)|BIT(53)|BIT(58)|BIT(61));
	if((r=hci_cmd_sync(hdev,HCI_OP_SET_EVENT_MASK,sizeof(mask),mask,HCI_INIT_TIMEOUT,NULL)))return r;
	if(hdev->br_capable){
		uint8_t mode=1;
		if((hdev->features[6]&8)&&(r=hci_cmd_sync(hdev,0x0c56,1,&mode,HCI_INIT_TIMEOUT,NULL)))return r;
		r=hci_cmd_sync(hdev,HCI_OP_WRITE_INQUIRY_MODE,1,&mode,HCI_INIT_TIMEOUT,NULL);
		if(r&&r!=ENOTSUP)return r;
		/* Without its name a controller still works; peers see only its address. */
		if((r=hci_apply_local_name_sync(hdev)))
			dev_warn(&hdev->dev,"cannot set the local name: %s",strerror(r));
	}
	if(hdev->le_capable){
		uint8_t support[]={1,0};
		if(hdev->br_capable&&(r=hci_cmd_sync(hdev,HCI_OP_WRITE_LE_HOST_SUPPORTED,2,support,HCI_INIT_TIMEOUT,NULL)))return r;
		if((r=read_reply(hdev,HCI_OP_LE_READ_LOCAL_FEATURES,9,&skb)))return r;
		memcpy(hdev->le_features,skb->data+1,8);
		kfree_skb(skb);
		bt_put_le64(mask,0x1f);
		if((r=hci_cmd_sync(hdev,HCI_OP_LE_SET_EVENT_MASK,sizeof(mask),mask,HCI_INIT_TIMEOUT,NULL)))return r;
		if((r=read_reply(hdev,HCI_OP_LE_READ_BUFFER_SIZE,4,&skb)))return r;
		if(bt_get_le16(skb->data+1)){
			hdev->le_mtu=bt_get_le16(skb->data+1);
			hdev->le_pkts=skb->data[3];
		}
		kfree_skb(skb);
	}
	return 0;
}
