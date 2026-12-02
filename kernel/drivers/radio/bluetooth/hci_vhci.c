/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "hci-vhci"
#include<errno.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/firmware/firmware.h>

struct vhci_data{
	const struct hci_vhci_ops*ops;
	void*data;
	bdaddr_t peer;
	bool connected;
};

static bool vhci_enabled;
static struct hci_dev*boot_controller;
REGISTER_CMDLINE(bluetooth_vhci){
	.key="bluetooth_vhci",.type=cmd_cb_bool,
	.target.boolean=&vhci_enabled,.val_len=sizeof(vhci_enabled),
};

int hci_vhci_recv(struct hci_dev*hdev,uint8_t type,const void*data,unsigned len){
	if(len>HCI_MAX_ACL_SIZE+4||(!data&&len))return EINVAL;
	struct sk_buff*skb=bt_skb_alloc(len,GFP_KERNEL);
	if(!skb)return ENOMEM;
	hci_skb_pkt_type(skb)=type;
	skb_put_data(skb,data,len);
	return hci_recv_frame(hdev,skb);
}

int hci_vhci_event(struct hci_dev*hdev,uint8_t event,const void*data,unsigned len){
	if(len>255||(!data&&len))return EINVAL;
	uint8_t packet[257];
	packet[0]=event;packet[1]=len;
	memcpy(packet+2,data,len);
	return hci_vhci_recv(hdev,HCI_EVENT_PKT,packet,len+2);
}

int hci_vhci_cmd_complete(struct hci_dev*hdev,uint16_t opcode,unsigned ncmd,const void*data,unsigned len){
	if(len>252)return EINVAL;
	uint8_t packet[255];
	packet[0]=ncmd;
	bt_put_le16(packet+1,opcode);
	memcpy(packet+3,data,len);
	return hci_vhci_event(hdev,HCI_EV_CMD_COMPLETE,packet,len+3);
}

static int advertise(struct hci_dev*hdev){
	uint8_t report[]={
		HCI_EV_LE_ADVERTISING_REPORT,1,0,0,0x66,0x55,0x44,0x33,0x22,0x11,
		16,2,1,6,12,9,'V','i','r','t','u','a','l',' ','H','I','D',0xd4,
	};
	int r=hci_vhci_event(hdev,HCI_EV_LE_META,report,sizeof(report));
	report[3]=1;
	return r?:hci_vhci_event(hdev,HCI_EV_LE_META,report,sizeof(report));
}

static int default_send(struct hci_dev*hdev,const struct sk_buff*skb){
	struct vhci_data*v=hci_get_drvdata(hdev);
	if(hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT){
		if(skb->len<8)return EPROTO;
		uint16_t handle=bt_get_le16(skb->data)&0x0fff;
		if(bt_get_le16(skb->data+6)==1&&skb->len==16&&skb->data[8]==2){
			uint8_t response[20]={0};
			bt_put_le16(response,handle|0x2000);bt_put_le16(response+2,16);
			bt_put_le16(response+4,12);bt_put_le16(response+6,1);
			response[8]=3;response[9]=skb->data[9];bt_put_le16(response+10,8);
			memcpy(response+14,skb->data+14,2);response[16]=2;
			int r=hci_vhci_recv(hdev,HCI_ACLDATA_PKT,response,sizeof(response));if(r)return r;
		}
		uint8_t completed[]={1,handle,handle>>8,1,0};
		return hci_vhci_event(hdev,0x13,completed,5);
	}
	if(hci_skb_pkt_type(skb)!=HCI_COMMAND_PKT||skb->len<3||skb->data[2]!=skb->len-3)return EPROTO;
	uint16_t opcode=bt_get_le16(skb->data);
	const uint8_t*param=skb->data+3;
	unsigned plen=skb->len-3,len=1;
	uint8_t reply[16]={0};
	unsigned expected=0;
	switch(opcode){
		case HCI_OP_SET_EVENT_MASK:case HCI_OP_LE_SET_EVENT_MASK:expected=8;break;
		case HCI_OP_WRITE_INQUIRY_MODE:expected=1;break;
		case HCI_OP_WRITE_LOCAL_NAME:expected=HCI_MAX_NAME_LENGTH;break;
		case 0x0c1a:case 0x200a:expected=1;break;
		case 0x2006:expected=15;break;
		case 0x2008:expected=32;break;
		case 0x0409:case 0x040a:expected=7;break;
		case 0x0c56:expected=1;break;
		case 0x0405:expected=13;break;
		case HCI_OP_DISCONNECT:case 0x0413:expected=3;break;
		case 0x0411:case 0x1408:expected=2;break;
		case 0x040b:expected=22;break;
		case 0x040c:case 0x042c:case 0x042d:expected=6;break;
		case 0x042b:expected=9;break;
		case 0x042e:expected=10;break;
		case 0x042f:expected=6;break;
		case HCI_OP_WRITE_LE_HOST_SUPPORTED:case HCI_OP_LE_SET_SCAN_ENABLE:expected=2;break;
		case HCI_OP_LE_SET_SCAN_PARAM:expected=7;break;
		case HCI_OP_INQUIRY:expected=5;break;
		default:break;
	}
	if(plen!=expected)return EPROTO;
	int r;
	switch(opcode){
		case 0x0c56:break;
		case 0x0c1a:case 0x2006:case 0x2008:case 0x200a:case 0x0409:case 0x040a:break;
		case 0x0405:
			{
				uint8_t status[]={v->connected?0x0c:0,1,0x05,0x04};
				if((r=hci_vhci_event(hdev,HCI_EV_CMD_STATUS,status,4))||v->connected)return r;
				memcpy(&v->peer,param,6);v->connected=true;
				uint8_t connected[11]={0,11,0};memcpy(connected+3,param,6);connected[9]=1;
				return hci_vhci_event(hdev,HCI_EV_CONN_COMPLETE,connected,11);
			}
		case HCI_OP_DISCONNECT:
			{
				uint8_t status[]={0,1,6,4},disconnected[]={0,param[0],param[1],0x13};v->connected=false;
				if((r=hci_vhci_event(hdev,HCI_EV_CMD_STATUS,status,4)))return r;
				return hci_vhci_event(hdev,HCI_EV_DISCONN_COMPLETE,disconnected,4);
			}
		case 0x0411:
			if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,1)))return r;
			return hci_vhci_event(hdev,0x17,&v->peer,6);
		case 0x040b:
			{
				uint8_t auth[]={0,11,0};
				if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,1)))return r;
				return hci_vhci_event(hdev,6,auth,3);
			}
		case 0x040c:
			if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,1)))return r;
			return hci_vhci_event(hdev,0x31,&v->peer,6);
		case 0x042b:
			{
				uint8_t confirm[10];memcpy(confirm,&v->peer,6);bt_put_le32(confirm+6,123456);
				if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,1)))return r;
				if(v->peer.b[0]==7)return hci_vhci_event(hdev,0x34,&v->peer,6);
				return hci_vhci_event(hdev,0x33,confirm,10);
			}
		case 0x042e:case 0x042c:
			{
				if(opcode==0x042e&&bt_get_le32(param+6)!=123456)return EACCES;
				uint8_t key[23],auth[]={0,11,0};memcpy(key,&v->peer,6);memset(key+6,0x55,16);key[22]=5;
				if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,1))||(r=hci_vhci_event(hdev,0x18,key,23)))return r;
				return hci_vhci_event(hdev,6,auth,3);
			}
		case 0x042d:case 0x042f:break;
		case 0x0413:
			{
				uint8_t encrypted[]={0,param[0],param[1],1};
				if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,1)))return r;
				return hci_vhci_event(hdev,8,encrypted,4);
			}
		case HCI_OP_RESET:
		case HCI_OP_SET_EVENT_MASK:
		case HCI_OP_LE_SET_EVENT_MASK:
		case HCI_OP_WRITE_INQUIRY_MODE:
		case HCI_OP_WRITE_LOCAL_NAME:
		case HCI_OP_WRITE_LE_HOST_SUPPORTED:
		case HCI_OP_LE_SET_SCAN_PARAM:
		case HCI_OP_LE_SET_SCAN_ENABLE:
		case HCI_OP_INQUIRY_CANCEL:break;
		case HCI_OP_READ_LOCAL_VERSION:
			len=9;reply[1]=12;reply[4]=12;reply[5]=0xff;reply[6]=0xff;
			break;
		case HCI_OP_READ_LOCAL_FEATURES:len=9;reply[5]=0x40;reply[7]=8;break;
		case HCI_OP_LE_READ_LOCAL_FEATURES:len=9;reply[1]=1;break;
		case HCI_OP_READ_BUFFER_SIZE:len=8;bt_put_le16(reply+1,1021);bt_put_le16(reply+4,8);break;
		case HCI_OP_LE_READ_BUFFER_SIZE:len=4;bt_put_le16(reply+1,251);reply[3]=8;break;
		case HCI_OP_READ_BD_ADDR:
			len=7;reply[1]=0x56;reply[2]=0x34;reply[3]=0x12;reply[6]=0x02;
			break;
		case 0x1408:len=4;memcpy(reply+1,param,2);reply[3]=16;break;
		case HCI_OP_INQUIRY:
			{
				uint8_t status[]={0,1,0x01,0x04};
				uint8_t result[]={1,0x06,0x05,0x04,0x03,0x02,0x01,1,0,0x40,0x25,0,0,0,0xd0};
				if((r=hci_vhci_event(hdev,HCI_EV_CMD_STATUS,status,sizeof(status))))return r;
				return hci_vhci_event(hdev,HCI_EV_INQUIRY_RESULT_WITH_RSSI,result,sizeof(result));
			}
		default:reply[0]=1;break;
	}
	if((r=hci_vhci_cmd_complete(hdev,opcode,1,reply,len)))return r;
	if(opcode==HCI_OP_LE_SET_SCAN_ENABLE&&plen==2&&param[0])return advertise(hdev);
	return 0;
}

static int vhci_send(struct hci_dev*hdev,struct sk_buff*skb){
	struct vhci_data*v=hci_get_drvdata(hdev);
	int r=v->ops&&v->ops->send?v->ops->send(hdev,skb,v->data):ENOSYS;
	if(r==ENOSYS)r=default_send(hdev,skb);
	if(!r)kfree_skb(skb);
	return r;
}

static int vhci_setup(struct hci_dev*hdev){
	struct vhci_data*v=hci_get_drvdata(hdev);
	return v->ops&&v->ops->setup?v->ops->setup(hdev,v->data):0;
}

static int vhci_close(struct hci_dev*hdev){
	struct vhci_data*v=hci_get_drvdata(hdev);
	return v->ops&&v->ops->close?v->ops->close(hdev,v->data):0;
}

struct hci_dev*hci_vhci_create(const struct hci_vhci_ops*ops,void*data){
	struct hci_dev*hdev=hci_alloc_dev();
	struct vhci_data*v=zalloc(sizeof(*v));
	int r=ENOMEM;
	if(!hdev||!v)goto fail;
	v->ops=ops;v->data=data;
	hci_set_drvdata(hdev,v);
	hdev->send=vhci_send;
	hdev->setup=vhci_setup;
	hdev->close=vhci_close;
	if(!(r=hci_register_dev(hdev)))return hdev;
fail:
	hci_free_dev(hdev);
	free(v);
	errno=r;
	return NULL;
}

int hci_vhci_destroy(struct hci_dev*hdev){
	int r=hci_unregister_dev(hdev);
	if(r)return r;
	free(hci_get_drvdata(hdev));
	hci_free_dev(hdev);
	return 0;
}

static int vhci_start(void*arg){
	(void)arg;
	if(firmware_root_wait())return EIO;
	boot_controller=hci_vhci_create(NULL,NULL);
	if(!boot_controller){log_error("cannot register virtual controller: %d",errno);return errno;}
	log_info("virtual controller available at %s",boot_controller->path);
	return 0;
}

static void vhci_init(void){
	if(!vhci_enabled)return;
	task*t=task_create_kernel("hci-vhci",vhci_start,NULL);
	if(t&&task_start(t))task_free(t);
}
KERNEL_CONSTRUCTOR(vhci_init);
