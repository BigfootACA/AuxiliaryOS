/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/hci_core.h>
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/smp.h>

static bool le_report(struct hci_dev*hdev,const uint8_t*data,unsigned len){
	if(!len)return false;
	unsigned count=data[0],offset=1;
	for(unsigned i=0;i<count;i++){
		if(len-offset<10)return false;
		unsigned size=10U+data[offset+8];
		if(size>len-offset)return false;
		offset+=size;
	}
	if(offset!=len)return false;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool scanning=hdev->powered&&hdev->le_scanning;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(!scanning)return true;
	offset=1;
	for(unsigned i=0;i<count;i++){
		const uint8_t*p=data+offset;
		bdaddr_t addr;
		memcpy(&addr,p+2,6);
		hci_device_found(hdev,&addr,p[1],true,(int8_t)p[9+p[8]],0,p+9,p[8]);
		offset+=10U+p[8];
	}
	return true;
}

static bool inquiry_result(struct hci_dev*hdev,uint8_t event,const uint8_t*data,unsigned len){
	if(!len)return false;
	unsigned count=data[0];
	unsigned stride=event==HCI_EV_EXTENDED_INQUIRY_RESULT?254:14;
	if(event==HCI_EV_INQUIRY_RESULT_WITH_RSSI&&count&&len==1U+count*15U)stride=15;
	if(len!=1U+count*stride)return false;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool scanning=hdev->powered&&hdev->inquiry;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	if(!scanning)return true;
	for(unsigned i=0;i<count;i++){
		const uint8_t*p=data+1+i*stride;
		unsigned class_offset=event==HCI_EV_INQUIRY_RESULT||stride==15?9:8;
		uint32_t dev_class=p[class_offset]|((uint32_t)p[class_offset+1]<<8)|((uint32_t)p[class_offset+2]<<16);
		bdaddr_t addr;
		memcpy(&addr,p,6);
		hci_device_found(hdev,&addr,0,false,event==HCI_EV_INQUIRY_RESULT?127:(int8_t)p[stride==15?14:13],
			dev_class,stride==254?p+14:NULL,stride==254?240:0);
	}
	return true;
}

void hci_event_packet(struct hci_dev*hdev,struct sk_buff*skb){
	if(skb->len<2||skb->data[1]!=skb->len-2)goto malformed;
	uint8_t event=skb->data[0];
	const uint8_t*data=skb->data+2;
	unsigned len=skb->len-2;
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool powered=hdev->powered;
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	switch(event){
		case 4:
			if(len!=10)goto malformed;
			if(powered)hci_mgmt_event(hdev,event,data,len);
			break;
		case 0x13:
			if(!len||len!=1U+data[0]*4U)goto malformed;
			hci_acl_completed(hdev,data,len);
			break;
		case HCI_EV_CMD_COMPLETE:
			if(len<4)goto malformed;
			hci_cmd_complete(hdev,bt_get_le16(data+1),data[0],data+3,len-3,skb);
			break;
		case HCI_EV_CMD_STATUS:
			if(len!=4)goto malformed;
			hci_cmd_complete(hdev,bt_get_le16(data+2),data[1],data,1,skb);
			break;
		case HCI_EV_VENDOR:
			if(hdev->recv_vendor)hdev->recv_vendor(hdev,data,len);
			break;
		case HCI_EV_LE_META:
			if(!len)goto malformed;
			if(data[0]==HCI_EV_LE_ADVERTISING_REPORT){
				if(!le_report(hdev,data+1,len-1))goto malformed;
			}else if(data[0]==HCI_EV_LE_CONN_COMPLETE){
				if(len!=19)goto malformed;
				if(!data[1]&&powered){
					bdaddr_t addr;
					memcpy(&addr,data+6,6);
					(void)hci_conn_complete_ext(hdev,bt_get_le16(data+2),&addr,true,data[5],data[4]);
					if(data[4]){hdev->advertising=false;hci_bus_update(hdev);}
				}
			}else if(data[0]==5){if(len!=13)goto malformed;if(powered)hci_mgmt_event(hdev,event,data+1,len-1);}
			break;
		case HCI_EV_CONN_COMPLETE:
			if(len!=11)goto malformed;
			if(!data[0]&&powered&&data[9]==1){
				bdaddr_t addr;
				memcpy(&addr,data+3,6);
				(void)hci_conn_complete(hdev,bt_get_le16(data+1),&addr,false);
			}
			break;
		case HCI_EV_DISCONN_COMPLETE:
			if(len!=4)goto malformed;
			if(!data[0])hci_conn_del(hdev,bt_get_le16(data+1));
			break;
		case HCI_EV_INQUIRY_RESULT:
		case HCI_EV_INQUIRY_RESULT_WITH_RSSI:
		case HCI_EV_EXTENDED_INQUIRY_RESULT:
			if(!inquiry_result(hdev,event,data,len))goto malformed;
			break;
		case HCI_EV_INQUIRY_COMPLETE:
			if(len!=1)goto malformed;
			{
				uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
				hdev->inquiry=false;
				spinlock_unlock_irqrestore(&hdev->lock,flags);
				hci_bus_update(hdev);
			}
			break;
		case 6:case 8:case 0x16:case 0x17:case 0x18:case 0x30:case 0x31:case 0x33:case 0x34:case 0x36:case 0x3b:
			hci_mgmt_event(hdev,event,data,len);break;
		default:break;
	}
	if(event!=HCI_EV_CMD_COMPLETE&&event!=HCI_EV_CMD_STATUS)
		hci_event_publish(hdev,skb);
	return;
malformed:
	__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);
}
