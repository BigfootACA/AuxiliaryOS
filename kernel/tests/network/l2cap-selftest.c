/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "l2cap-test"
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/tests/selftest.h>

struct l2cap_test{
	uint8_t wire[64][80];
	unsigned len[64],count,received,states,closed;
	uint8_t payload[128];
};

static unsigned passed,failed;

static bool check(bool ok,const char*text){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",text);
	return ok;
}

static int send_packet(struct hci_dev*hdev,const struct sk_buff*skb,void*arg){
	struct l2cap_test*t=arg;
	(void)hdev;
	if(hci_skb_pkt_type(skb)!=HCI_ACLDATA_PKT)return ENOSYS;
	if(t->count==ARRAY_SIZE(t->wire)||skb->len>sizeof(t->wire[0]))return EMSGSIZE;
	memcpy(t->wire[t->count],skb->data,skb->len);
	t->len[t->count++]=skb->len;
	return 0;
}

static const struct hci_vhci_ops controller={.send=send_packet};

static void receive(struct l2cap_chan*chan,struct sk_buff*skb){
	struct l2cap_test*t=chan->data;
	t->received++;
	memcpy(t->payload,skb->data,MIN(skb->len,sizeof(t->payload)));
	kfree_skb(skb);
}

static void changed(struct l2cap_chan*chan,int error){
	struct l2cap_test*t=chan->data;
	if(error)t->closed++;
	else t->states++;
}

static const struct l2cap_ops channel_ops={.recv=receive,.state_change=changed};
static struct l2cap_test*fixed_test;

static void fixed_receive(struct hci_conn*conn,uint16_t cid,struct sk_buff*skb){
	(void)conn;
	if(cid==L2CAP_CID_ATT){fixed_test->received++;memcpy(fixed_test->payload,skb->data,MIN(skb->len,sizeof(fixed_test->payload)));}
	kfree_skb(skb);
}

static void drain(struct hci_dev*hdev){flush_work(&hdev->rx_work);hci_mgmt_flush(hdev);flush_work(&hdev->acl_work);}

static void credits(struct hci_dev*hdev,unsigned handle,unsigned count){
	uint8_t event[]={1,handle,handle>>8,count,count>>8};
	hci_vhci_event(hdev,0x13,event,sizeof(event));
	drain(hdev);
}

static void inject(struct hci_dev*hdev,unsigned handle,unsigned pb,const uint8_t*data,unsigned len){
	uint8_t packet[128];
	bt_put_le16(packet,handle|(pb<<12));bt_put_le16(packet+2,len);
	memcpy(packet+4,data,len);
	hci_vhci_recv(hdev,HCI_ACLDATA_PKT,packet,len+4);
	drain(hdev);
}

static void signal(struct hci_dev*hdev,unsigned handle,uint8_t code,uint8_t ident,const uint8_t*data,unsigned len){
	uint8_t packet[80]={0};
	bt_put_le16(packet,len+4);bt_put_le16(packet+2,1);
	packet[4]=code;packet[5]=ident;bt_put_le16(packet+6,len);memcpy(packet+8,data,len);
	inject(hdev,handle,2,packet,len+8);
}

static void test_channels(struct hci_dev*hdev,struct hci_conn*conn,struct l2cap_test*t){
	hdev->acl_mtu=64;hdev->acl_pkts=16;
	struct l2cap_chan*c=l2cap_chan_connect(conn,L2CAP_PSM_HIDP_CTRL,&channel_ops,t);
	if(!check(c!=NULL,"allocate a basic-mode HID control channel"))return;
	drain(hdev);
	check(c->state==L2CAP_CONNECTING&&c->scid>=0x40&&t->wire[t->count-1][8]==2,
		"a channel starts with a connection request and dynamic source CID");
	uint8_t response[8]={0};
	bt_put_le16(response,0x80);bt_put_le16(response+2,c->scid);
	signal(hdev,conn->handle,3,c->ident+1,response,8);
	check(c->state==L2CAP_CONNECTING,"a mismatched identifier cannot complete a channel request");
	signal(hdev,conn->handle,3,c->ident,response,8);
	check(c->state==L2CAP_CONFIG&&c->dcid==0x80&&t->wire[t->count-1][8]==4,
		"a successful response starts MTU/basic-mode configuration");
	uint8_t req[8]={0},rsp[6]={0};
	bt_put_le16(req,c->scid);req[4]=1;req[5]=2;bt_put_le16(req+6,64);
	signal(hdev,conn->handle,4,44,req,8);
	check(c->state==L2CAP_CONFIG&&c->omtu==64&&!t->states,"remote configuration alone does not open the channel");
	bt_put_le16(rsp,c->scid);
	signal(hdev,conn->handle,5,c->config_ident,rsp,6);
	check(c->state==L2CAP_CONNECTED&&t->states==1,"both acknowledged configurations open the channel");
	check(l2cap_chan_send(c,t->payload,65)==EMSGSIZE,"outbound SDUs obey the negotiated peer MTU");
	uint8_t data[]={3,0,0,0,0xa1,0x01,0x04};
	bt_put_le16(data+2,c->scid);
	inject(hdev,conn->handle,2,data,sizeof(data));
	check(t->received==1&&t->payload[0]==0xa1&&t->payload[2]==4,"dynamic CID data reaches its channel callback");
	uint8_t close[4];bt_put_le16(close,c->scid);bt_put_le16(close+2,c->dcid);
	signal(hdev,conn->handle,6,45,close,4);
	check(c->state==L2CAP_CLOSED&&t->closed==1&&!c->listed,"peer disconnect detaches the channel before notification");
	check(l2cap_chan_send(c,data,1)==ENOTCONN,"closed channels cannot send");
	l2cap_chan_put(c);
}

static int l2cap_selftest(void){
	struct l2cap_test*t=zalloc(sizeof(*t));
	struct hci_dev*hdev=t?hci_vhci_create(&controller,t):NULL;
	struct hci_conn*conn=NULL,*le=NULL;
	bdaddr_t peer={{1,2,3,4,5,6}};
	passed=failed=0;
	if(!check(hdev!=NULL,"create an ACL-capable scripted controller")){free(t);return EIO;}
	if(!check(!hci_set_powered(hdev,true),"initialize BR/EDR and LE controller buffer pools"))goto done;
	check(hdev->acl_mtu==1021&&hdev->le_mtu==251&&hdev->acl_pkts==8&&hdev->le_pkts==8,
		"BR/EDR and LE retain independent advertised buffers");
	if(!check(!hci_conn_complete(hdev,0x0b,&peer,false),"create an ACL connection with L2CAP state"))goto done;
	conn=hci_conn_lookup_handle(hdev,0x0b);
	hdev->acl_mtu=8;hdev->acl_pkts=1;
	uint8_t payload[20];for(unsigned i=0;i<sizeof(payload);i++)payload[i]=i;
	check(!l2cap_send(conn,0x40,payload,sizeof(payload)),"queue an SDU requiring three ACL fragments");
	drain(hdev);
	check(t->count==1&&t->len[0]==12&&(bt_get_le16(t->wire[0])&0x3000)==0x2000&&conn->sent==1,
		"one controller credit sends only the first fragment");
	credits(hdev,0x0b,1);
	check(t->count==2&&(bt_get_le16(t->wire[1])&0x3000)==0x1000,"completed packets release exactly one queued continuation");
	credits(hdev,0x0b,1);credits(hdev,0x0b,1);
	check(t->count==3&&!conn->sent&&!hdev->acl_sent&&skb_queue_empty(&hdev->acl_q),
		"all fragments retire without leaking controller credits");
	check(!memcmp(t->wire[0]+8,payload,4)&&!memcmp(t->wire[1]+4,payload+4,8)&&!memcmp(t->wire[2]+4,payload+12,8),
		"fragmentation preserves the complete L2CAP payload");
	uint64_t malformed=hdev->malformed;
	credits(hdev,0x0b,0xffff);
	check(hdev->malformed==malformed+1&&!hdev->acl_sent,"excess completions cannot underflow credits");
	test_channels(hdev,conn,t);
	if(!check(!hci_conn_complete(hdev,0x0c,&peer,true),"create an LE fixed-channel connection"))goto done;
	le=hci_conn_lookup_handle(hdev,0x0c);le->l2cap->fixed_recv=fixed_receive;fixed_test=t;
	unsigned before=t->received;
	uint8_t packet[]={5,0,4,0,1,2,3,4,5};
	inject(hdev,0x0c,2,packet,5);
	check(t->received==before&&le->l2cap->rx_skb,"partial L2CAP SDUs remain private to the link");
	inject(hdev,0x0c,1,packet+5,4);
	check(t->received==before+1&&!memcmp(t->payload,packet+4,5)&&!le->l2cap->rx_skb,
		"fragmented ATT data is delivered only when fully reassembled");
	malformed=hdev->malformed;
	inject(hdev,0x0c,1,packet,1);
	inject(hdev,0x0c,2,packet,5);inject(hdev,0x0c,1,packet,5);
	check(hdev->malformed==malformed+2&&!le->l2cap->rx_skb,"orphan and overrunning continuations are discarded");
	packet[0]=1;packet[1]=0x20;
	inject(hdev,0x0c,2,packet,5);
	check(hdev->malformed==malformed+3&&!le->l2cap->rx_skb,"oversized L2CAP lengths cannot allocate unbounded buffers");
	check(!l2cap_send(le,L2CAP_CID_ATT,payload,3),"LE ACL uses its independent buffer pool");
	drain(hdev);
	check(le->sent==1&&hdev->le_sent==1,"LE accounting is separate from BR/EDR credits");
	hci_conn_del(hdev,0x0c);
	hci_mgmt_flush(hdev);
	check(!hdev->le_sent&&le->closed&&le->l2cap->closed,"disconnect reclaims outstanding credits and closes the L2CAP link");
done:
	hci_conn_put(le);hci_conn_put(conn);
	check(!hci_vhci_destroy(hdev),"controller teardown drains all ACL queues and link state");
	free(t);fixed_test=NULL;
	log_info("L2CAP self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(l2cap,"l2cap","Bluetooth ACL and L2CAP channels",l2cap_selftest,SELFTEST_DEFAULT);
