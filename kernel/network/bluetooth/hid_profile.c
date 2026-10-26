/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/profile.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/interaction/input/hid.h>
#include<kernel/time/timer.h>
#include<stdio.h>

enum profile_state{PROFILE_SDP,PROFILE_HID,ATT_MTU,ATT_SERVICE,ATT_CHARS,ATT_MAP,ATT_DESCS,ATT_REF,ATT_CCCD,
	PROFILE_READY,PROFILE_FAILED};
struct report_char{uint16_t decl,value,end,ref,cccd;uint8_t id,type,properties;};
struct bt_profile{
	struct hci_conn*conn;
	struct l2cap_chan*sdp,*control,*interrupt;
	hid_device*hid;
	enum profile_state state;
	uint8_t descriptor[4096],continuation[16];
	unsigned length,continuation_len,transactions,reports,index,nchars;
	uint16_t transaction,mtu,start,end,map,protocol,scan;
	uint64_t deadline;
	struct report_char chars[32],report[16];
	uint16_t uuid[32];
	mutex request_lock;
	spinlock response_lock;
	completion reply;
	workqueue*input_wq;
	work_struct input_work;
	struct sk_buff_head input_queue;
	uint8_t response[520];
	unsigned response_len;
	int response_error;
	uint8_t pending_opcode;
	bool closing,protocol_ready,initializing;
};

struct sdp_element{unsigned type,len,total;const uint8_t*data;};

static bool element(const uint8_t*p,unsigned len,struct sdp_element*e){
	if(!len)return false;
	unsigned size=p[0]&7,head=1,n=0;
	if((p[0]>>3)==0)n=0;
	else if(size<5)n=1U<<size;
	else{
		unsigned bytes=1U<<(size-5);
		if(len<1U+bytes)return false;
		for(unsigned i=0;i<bytes;i++)n=(n<<8)|p[1+i];
		head+=bytes;
	}
	if(n>len-head)return false;
	*e=(struct sdp_element){.type=p[0]>>3,.len=n,.total=head+n,.data=p+head};
	return true;
}

static int descriptor_list(const uint8_t*p,unsigned len,unsigned depth,const uint8_t**out,unsigned*size){
	if(depth>8)return E2BIG;
	bool report=false;
	while(len){
		struct sdp_element e;
		if(!element(p,len,&e))return EPROTO;
		if(e.type==1&&e.len==1)report=e.data[0]==0x22;
		else if(report&&e.type==4){
			if(!e.len||e.len>4096)return EMSGSIZE;
			*out=e.data;*size=e.len;report=false;
		}else if(e.type==6){
			int r=descriptor_list(e.data,e.len,depth+1,out,size);
			if(r)return r;
		}
		p+=e.total;len-=e.total;
	}
	return 0;
}

static int attributes(const uint8_t*p,unsigned len,unsigned depth,const uint8_t**out,unsigned*size){
	if(depth>8)return E2BIG;
	bool hid=false;
	while(len){
		struct sdp_element e;
		if(!element(p,len,&e))return EPROTO;
		if(e.type==1&&e.len==2)hid=e.data[0]==2&&e.data[1]==6;
		else if(e.type==6){
			int r=hid?descriptor_list(e.data,e.len,0,out,size):attributes(e.data,e.len,depth+1,out,size);
			if(r)return r;
			hid=false;
		}else hid=false;
		p+=e.total;len-=e.total;
	}
	return 0;
}

int bt_sdp_hid_descriptor(const uint8_t*data,unsigned len,const uint8_t**descriptor,unsigned*size){
	if(!data||!descriptor||!size||len>4096)return EINVAL;
	*descriptor=NULL;*size=0;
	int r=attributes(data,len,0,descriptor,size);
	return r?:*descriptor?0:ENOENT;
}

static void fail(struct bt_profile*p,int error){
	if(p->state==PROFILE_FAILED||p->closing)return;
	p->state=PROFILE_FAILED;
	hci_mgmt_notify(p->conn,"ProfileFailed",error,0);
}

static int att_send(struct bt_profile*p,const uint8_t*data,unsigned len){
	if(p->closing||!p->conn->encrypted)return EACCES;
	return l2cap_send(p->conn,L2CAP_CID_ATT,data,len);
}

static int raw_request(hid_device*hid,unsigned id,uint8_t*data,size_t len,unsigned type,bool get,size_t*actual){
	struct bt_profile*p=hid_get_drvdata(hid);
	int r=mutex_lock(&p->request_lock);
	if(r)return r;
	*actual=0;
	if(p->closing||p->state!=PROFILE_READY||p->initializing){r=ENODEV;goto done;}
	uint8_t packet[520];
	unsigned size=0;
	if(!len||len>sizeof(packet)-3){r=EMSGSIZE;goto done;}
	if(p->conn->le){
		struct report_char*c=NULL;
		for(unsigned i=0;i<p->reports;i++)if(p->report[i].id==id&&p->report[i].type==type+1){c=&p->report[i];break;}
		if(!c){r=ENOENT;goto done;}
		packet[0]=get?0x0a:0x12;bt_put_le16(packet+1,c->value);size=3;
		if(!get){memcpy(packet+size,data+1,len-1);size+=len-1;}
		if(size>p->mtu){r=EMSGSIZE;goto done;}
	}else{
		packet[0]=(get?0x40:0x50)|(type+1);size=1;
		if(get)packet[size++]=id;
		else{unsigned skip=id?0:1;memcpy(packet+size,data+skip,len-skip);size+=len-skip;}
	}
	completion_reinit(&p->reply);
	uintn_t flags=spinlock_lock_irqsave(&p->response_lock);
	p->pending_opcode=packet[0];p->response_error=0;p->response_len=0;
	spinlock_unlock_irqrestore(&p->response_lock,flags);
	r=p->conn->le?att_send(p,packet,size):l2cap_chan_send(p->control,packet,size);
	if(!r)r=wait_for_completion_timeout(&p->reply,2000);
	flags=spinlock_lock_irqsave(&p->response_lock);
	if(!r)r=p->response_error;
	if(!r){
		if(get){
			unsigned skip=0;
			if(!p->conn->le&&id){
				if(!p->response_len||p->response[0]!=id)r=EPROTO;
				else skip=1;
			}
			if(!r){unsigned count=MIN(p->response_len-skip,len-1);data[0]=id;memcpy(data+1,p->response+skip,count);*actual=count+1;}
		}else *actual=len;
	}
	p->pending_opcode=0;
	spinlock_unlock_irqrestore(&p->response_lock,flags);
done:
	mutex_unlock(&p->request_lock);
	return r;
}

static const struct hid_ll_driver hid_driver={.raw_request=raw_request};

static void input_work(work_struct*work){
	struct bt_profile*p=container_of(work,struct bt_profile,input_work);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&p->input_queue))){
		if(!p->closing&&p->hid)hid_input_report(p->hid,skb->data,skb->len);
		kfree_skb(skb);
	}
}

static void input_report(struct bt_profile*p,const uint8_t*data,unsigned len){
	if(p->closing||len>4096)return;
	struct sk_buff*skb=bt_skb_alloc(len,GFP_KERNEL);
	if(!skb)return;
	skb_put_data(skb,data,len);
	uintn_t flags=spinlock_lock_irqsave(&p->input_queue.lock);
	if(p->input_queue.qlen==32){spinlock_unlock_irqrestore(&p->input_queue.lock,flags);kfree_skb(skb);return;}
	__skb_queue_tail(&p->input_queue,skb);
	spinlock_unlock_irqrestore(&p->input_queue.lock,flags);
	if(p->state==PROFILE_READY)queue_work(p->input_wq,&p->input_work);
}

static int register_hid(struct bt_profile*p){
	if(p->hid)return 0;
	input_id id={.bustype=BUS_BLUETOOTH};
	char phys[64],addr[18];ba2str(&p->conn->dst,addr);
	snprintf(phys,sizeof(phys),"bluetooth/%s/input0",addr);
	p->hid=hid_allocate_device(&p->conn->hdev->dev,&id,"Bluetooth HID",phys,&hid_driver,p);
	if(!p->hid)return ENOMEM;
	p->initializing=true;
	int r=hid_add_device(p->hid,p->descriptor,p->length);
	p->initializing=false;
	if(r){hid_destroy_device(p->hid);p->hid=NULL;return r;}
	p->state=PROFILE_READY;
	queue_work(p->input_wq,&p->input_work);
	hci_mgmt_notify(p->conn,"ProfileReady",0,0);
	return 0;
}

static int sdp_request(struct bt_profile*p){
	uint8_t request[40]={6};
	unsigned size=5;
	p->transaction++;
	request[1]=p->transaction>>8;request[2]=p->transaction;
	const uint8_t body[]={0x35,3,0x19,0x11,0x24,0x10,0,0x35,5,0x0a,0,0,0xff,0xff};
	memcpy(request+size,body,sizeof(body));size+=sizeof(body);
	request[size++]=p->continuation_len;memcpy(request+size,p->continuation,p->continuation_len);size+=p->continuation_len;
	request[3]=(size-5)>>8;request[4]=size-5;
	return l2cap_chan_send(p->sdp,request,size);
}

static void sdp_receive(struct l2cap_chan*chan,struct sk_buff*skb);
static void hid_receive(struct l2cap_chan*chan,struct sk_buff*skb);
static void channel_state(struct l2cap_chan*chan,int error);
static int accept_channel(struct l2cap_chan*chan){
	struct bt_profile*p=chan->data;
	if(p->closing||p->state==PROFILE_FAILED)return EACCES;
	struct l2cap_chan**slot=chan->psm==L2CAP_PSM_HIDP_CTRL?&p->control:&p->interrupt;
	if(*slot)return EALREADY;
	*slot=chan;return 0;
}
static const struct l2cap_ops sdp_ops={.recv=sdp_receive,.state_change=channel_state};
static const struct l2cap_ops hid_ops={.accept=accept_channel,.recv=hid_receive,.state_change=channel_state};

static void channel_state(struct l2cap_chan*chan,int error){
	struct bt_profile*p=chan->data;
	if(p->closing)return;
	if(error){fail(p,error);return;}
	int r=0;
	if(chan->psm==L2CAP_PSM_SDP){p->sdp=chan;r=sdp_request(p);}
	else if(chan->psm==L2CAP_PSM_HIDP_CTRL){p->control=chan;if(p->state!=PROFILE_SDP){uint8_t protocol=0x71;r=l2cap_chan_send(chan,&protocol,1);}}
	else{p->interrupt=chan;if(p->protocol_ready&&p->control&&p->control->state==L2CAP_CONNECTED)r=register_hid(p);}
	if(r)fail(p,r);
}

static void sdp_receive(struct l2cap_chan*chan,struct sk_buff*skb){
	struct bt_profile*p=chan->data;
	const uint8_t*d=skb->data;
	unsigned len=skb->len;
	int r=EPROTO;
	if(p->closing||p->state!=PROFILE_SDP)goto done;
	if(len<8||d[0]!=7||((unsigned)d[1]<<8|d[2])!=p->transaction||((unsigned)d[3]<<8|d[4])!=len-5)goto done;
	unsigned bytes=(unsigned)d[5]<<8|d[6];
	if(bytes>len-8||p->length+bytes>sizeof(p->descriptor))goto done;
	unsigned cont=d[7+bytes];
	if(cont>16||len!=bytes+8+cont||++p->transactions>16)goto done;
	memcpy(p->descriptor+p->length,d+7,bytes);p->length+=bytes;
	if(cont){
		if(p->continuation_len==cont&&!memcmp(p->continuation,d+8+bytes,cont))goto done;
		memcpy(p->continuation,d+8+bytes,cont);p->continuation_len=cont;
		r=sdp_request(p);
	}else{
		const uint8_t*descriptor;unsigned size;
		if((r=bt_sdp_hid_descriptor(p->descriptor,p->length,&descriptor,&size)))goto done;
		memmove(p->descriptor,descriptor,size);p->length=size;p->state=PROFILE_HID;
		if(!p->control)p->control=l2cap_chan_connect(p->conn,L2CAP_PSM_HIDP_CTRL,&hid_ops,p);
		else if(p->control->state==L2CAP_CONNECTED){uint8_t protocol=0x71;r=l2cap_chan_send(p->control,&protocol,1);}
		if(!p->interrupt)p->interrupt=l2cap_chan_connect(p->conn,L2CAP_PSM_HIDP_INTR,&hid_ops,p);
		if(!p->control||!p->interrupt)r=errno?:ENOMEM;
	}
done:
	if(r)fail(p,r);
	kfree_skb(skb);
}

static void raw_reply(struct bt_profile*p,const uint8_t*data,unsigned len,int error){
	uintn_t flags=spinlock_lock_irqsave(&p->response_lock);
	if(p->pending_opcode){
		if(len>sizeof(p->response))error=EMSGSIZE;
		else{memcpy(p->response,data,len);p->response_len=len;}
		p->response_error=error;complete(&p->reply);
	}
	spinlock_unlock_irqrestore(&p->response_lock,flags);
}

static void hid_receive(struct l2cap_chan*chan,struct sk_buff*skb){
	struct bt_profile*p=chan->data;
	if(p->closing||!p->conn->encrypted||!skb->len)goto done;
	uint8_t header=skb->data[0];
	if(chan==p->interrupt){
		if(header==0xa1)input_report(p,skb->data+1,skb->len-1);
	}else if((header&0xf0)==0){
		if(p->state==PROFILE_HID){
			if(header){fail(p,EACCES);goto done;}
			p->protocol_ready=true;
			if(p->interrupt&&p->interrupt->state==L2CAP_CONNECTED){int r=register_hid(p);if(r)fail(p,r);}
		}else if(header||(__atomic_load_n(&p->pending_opcode,__ATOMIC_ACQUIRE)&0xf0)==0x50)raw_reply(p,NULL,0,header?EIO:0);
	}else if((header&0xf0)==0xa0){
		uint8_t pending=__atomic_load_n(&p->pending_opcode,__ATOMIC_ACQUIRE);
		if((pending&0xf0)==0x40&&(pending&0x0f)==(header&0x0f))raw_reply(p,skb->data+1,skb->len-1,0);
	}
done:
	kfree_skb(skb);
}

static int att_range(struct bt_profile*p,uint8_t opcode,uint16_t start,uint16_t end,uint16_t uuid){
	uint8_t request[7]={opcode};bt_put_le16(request+1,start);bt_put_le16(request+3,end);bt_put_le16(request+5,uuid);
	return att_send(p,request,opcode==4?5:7);
}

static int att_read(struct bt_profile*p,uint16_t handle,unsigned offset){
	uint8_t request[5]={offset?0x0c:0x0a};bt_put_le16(request+1,handle);bt_put_le16(request+3,offset);
	return att_send(p,request,offset?5:3);
}

static int next_report(struct bt_profile*p){
	if(p->index==p->reports)return register_hid(p);
	struct report_char*c=&p->report[p->index];
	p->scan=c->value+1;p->state=ATT_DESCS;
	if(p->scan>c->end)return EPROTO;
	return att_range(p,4,p->scan,c->end,0);
}

static int descriptors_done(struct bt_profile*p){
	struct report_char*c=&p->report[p->index];
	if(!c->ref)return EPROTO;
	p->state=ATT_REF;
	return att_read(p,c->ref,0);
}

static int chars_done(struct bt_profile*p){
	for(unsigned i=0;i<p->nchars;i++){
		struct report_char*c=&p->chars[i];
		c->end=i+1<p->nchars?p->chars[i+1].decl-1:p->end;
		if(p->uuid[i]==0x2a4b)p->map=c->value;
		else if(p->uuid[i]==0x2a4e)p->protocol=c->value;
		else if(p->uuid[i]==0x2a4d){
			if(p->reports==ARRAY_SIZE(p->report))return E2BIG;
			p->report[p->reports++]=*c;
		}
	}
	if(!p->map||!p->reports)return ENODEV;
	p->state=ATT_MAP;p->length=0;
	return att_read(p,p->map,0);
}

static int map_done(struct bt_profile*p){
	if(!p->length)return EPROTO;
	if(p->protocol){uint8_t write[]={0x52,p->protocol,p->protocol>>8,1};int r=att_send(p,write,4);if(r)return r;}
	p->index=0;
	return next_report(p);
}

void bt_profile_recv(struct hci_conn*conn,struct sk_buff*skb){
	struct bt_profile*p=conn->profile;
	const uint8_t*d=skb->data;
	unsigned len=skb->len;
	int r=EPROTO;
	if(!p||p->closing||!conn->encrypted||!len)goto done;
	if(len>p->mtu)goto done;
	if(d[0]==0x1b||d[0]==0x1d){
		if(len<3)goto done;
		if(d[0]==0x1d){uint8_t ack=0x1e;att_send(p,&ack,1);}
		if(p->state!=PROFILE_FAILED){
			for(unsigned i=0;i<p->reports;i++)if(p->report[i].value==bt_get_le16(d+1)&&p->report[i].type==1){
				uint8_t report[520];unsigned size=0;
				if(p->report[i].id)report[size++]=p->report[i].id;
				if(len-3>sizeof(report)-size)break;
				memcpy(report+size,d+3,len-3);input_report(p,report,size+len-3);break;
			}
		}
		r=0;goto done;
	}
	if(p->state==PROFILE_READY){
		uint8_t pending=__atomic_load_n(&p->pending_opcode,__ATOMIC_ACQUIRE);
		if(pending&&d[0]==1&&len==5&&d[1]==pending){raw_reply(p,NULL,0,EACCES);r=0;}
		else if(pending==0x0a&&d[0]==0x0b){raw_reply(p,d+1,len-1,0);r=0;}
		else if(pending==0x12&&d[0]==0x13&&len==1){raw_reply(p,NULL,0,0);r=0;}
		goto done;
	}
	if(d[0]==1){
		if(len!=5)goto done;
		if(p->state==ATT_CHARS&&d[1]==8&&d[4]==0x0a)r=chars_done(p);
		else if(p->state==ATT_DESCS&&d[1]==4&&d[4]==0x0a)r=descriptors_done(p);
		else if(p->state==ATT_MAP&&d[1]==0x0c&&d[4]==7)r=map_done(p);
		goto done;
	}
	switch(p->state){
		case ATT_MTU:
			if(d[0]!=3||len!=3||bt_get_le16(d+1)<23)break;
			p->mtu=MIN(bt_get_le16(d+1),247);p->state=ATT_SERVICE;p->scan=1;
			r=att_range(p,0x10,1,0xffff,0x2800);break;
		case ATT_SERVICE:
			if(d[0]!=0x11||len<2||(d[1]!=6&&d[1]!=20)||len<2U+d[1]||(len-2)%d[1])break;
			for(unsigned off=2;off<len;off+=d[1]){
				unsigned start=bt_get_le16(d+off),end=bt_get_le16(d+off+2);
				if(start<p->scan||end<start){r=EPROTO;goto done;}
				if(d[1]==6&&bt_get_le16(d+off+4)==0x1812){p->start=start;p->end=end;break;}
				p->scan=end==0xffff?0:end+1;
			}
			if(p->start){p->state=ATT_CHARS;p->scan=p->start;r=att_range(p,8,p->scan,p->end,0x2803);}
			else r=p->scan?att_range(p,0x10,p->scan,0xffff,0x2800):ENODEV;
			break;
		case ATT_CHARS:
			if(d[0]!=9||len<2||(d[1]!=7&&d[1]!=21)||len<2U+d[1]||(len-2)%d[1])break;
			for(unsigned off=2;off<len;off+=d[1]){
				if(p->nchars==ARRAY_SIZE(p->chars)){r=E2BIG;goto done;}
				struct report_char*c=&p->chars[p->nchars];
				c->decl=bt_get_le16(d+off);c->properties=d[off+2];c->value=bt_get_le16(d+off+3);
				if(c->decl<p->scan||c->value<=c->decl||c->value>p->end){r=EPROTO;goto done;}
				p->uuid[p->nchars++]=d[1]==7?bt_get_le16(d+off+5):0;
				p->scan=c->decl==0xffff?0:c->decl+1;
			}
			r=p->scan&&p->scan<=p->end?att_range(p,8,p->scan,p->end,0x2803):chars_done(p);break;
		case ATT_MAP:
			if(d[0]!=(p->length?0x0d:0x0b)||len-1>sizeof(p->descriptor)-p->length)break;
			memcpy(p->descriptor+p->length,d+1,len-1);p->length+=len-1;
			r=len==p->mtu?att_read(p,p->map,p->length):map_done(p);break;
		case ATT_DESCS:
			{
				if(d[0]!=5||len<2||(d[1]!=1&&d[1]!=2))break;
				unsigned stride=d[1]==1?4:18;
				if(len<2+stride||(len-2)%stride)break;
				struct report_char*c=&p->report[p->index];
				for(unsigned off=2;off<len;off+=stride){
					unsigned handle=bt_get_le16(d+off);
					if(handle<p->scan||handle>c->end){r=EPROTO;goto done;}
					if(stride==4){unsigned uuid=bt_get_le16(d+off+2);if(uuid==0x2902)c->cccd=handle;else if(uuid==0x2908)c->ref=handle;}
					p->scan=handle+1;
				}
				r=p->scan<=c->end?att_range(p,4,p->scan,c->end,0):descriptors_done(p);break;
			}
		case ATT_REF:
			{
				if(d[0]!=0x0b||len!=3||d[2]<1||d[2]>3)break;
				struct report_char*c=&p->report[p->index];c->id=d[1];c->type=d[2];
				if(c->type==1){
					if(!c->cccd||!(c->properties&0x30))break;
					uint8_t write[]={0x12,c->cccd,c->cccd>>8,c->properties&0x10?1:2,0};
					p->state=ATT_CCCD;r=att_send(p,write,5);
				}else{p->index++;r=next_report(p);}break;
			}
		case ATT_CCCD:
			if(d[0]!=0x13||len!=1)break;
			p->index++;r=next_report(p);break;
		default:break;
	}
done:
	if(p&&r)fail(p,r);
	kfree_skb(skb);
}

static int connect_owner(struct hci_conn*conn,void*data){
	(void)data;
	if(!conn||conn->closed||conn->security_failed||!conn->encrypted||(conn->require_mitm&&!conn->authenticated))return EACCES;
	if(conn->profile)return EALREADY;
	struct bt_profile*p=zalloc(sizeof(*p));
	if(!p)return ENOMEM;
	p->conn=conn;p->mtu=23;
	p->deadline=timer_read_milliseconds()+30000;
	skb_queue_head_init(&p->input_queue);INIT_WORK(&p->input_work,input_work);
	if(!(p->input_wq=alloc_ordered_workqueue("bluetooth-hid-input",0))){free(p);return ENOMEM;}
	mutex_init(&p->request_lock,"bluetooth-hid-request");spinlock_init(&p->response_lock);completion_init(&p->reply,"bluetooth-hid-reply");
	__atomic_store_n(&conn->profile,p,__ATOMIC_RELEASE);
	int r=0;
	if(conn->le){
		p->state=ATT_MTU;
		uint8_t request[]={2,247,0};r=att_send(p,request,3);
	}else{
		p->state=PROFILE_SDP;
		r=l2cap_chan_listen(conn,L2CAP_PSM_HIDP_CTRL,&hid_ops,p);
		if(!r)r=l2cap_chan_listen(conn,L2CAP_PSM_HIDP_INTR,&hid_ops,p);
		if(!r)p->sdp=l2cap_chan_connect(conn,L2CAP_PSM_SDP,&sdp_ops,p);
		if(!p->sdp)r=errno?:ENOMEM;
	}
	if(r)fail(p,r);
	return r;
}

int bt_profile_connect(struct hci_conn*conn){return conn?hci_conn_call(conn,connect_owner,NULL):EINVAL;}

void bt_profile_incoming(struct hci_conn*conn,uint16_t psm){
	if((psm==L2CAP_PSM_HIDP_CTRL||psm==L2CAP_PSM_HIDP_INTR)&&!conn->profile&&conn->encrypted)
		bt_profile_connect(conn);
}

static int ready_owner(struct hci_conn*conn,void*data){
	(void)data;return conn->profile&&conn->profile->state==PROFILE_READY;
}

bool bt_profile_ready(struct hci_conn*conn){return hci_conn_call(conn,ready_owner,NULL)==1;}

struct input_barrier{work_struct work;completion done;};

static void input_barrier_work(work_struct*work){
	struct input_barrier*b=container_of(work,struct input_barrier,work);complete(&b->done);
}

static int input_barrier_owner(struct hci_conn*conn,void*data){
	struct input_barrier*b=data;
	return conn->profile&&queue_work(conn->profile->input_wq,&b->work);
}

void bt_profile_flush(struct hci_conn*conn){
	struct input_barrier b;
	INIT_WORK(&b.work,input_barrier_work);completion_init(&b.done,"hid-input-barrier");
	if(hci_conn_call(conn,input_barrier_owner,&b)==1)while(wait_for_completion(&b.done)==EINTR);
}

void bt_profile_timeout(struct hci_conn*conn,uint64_t now){
	if(conn->profile&&conn->profile->state!=PROFILE_READY&&now>conn->profile->deadline)fail(conn->profile,ETIMEDOUT);
}

static int close_owner(struct hci_conn*conn,void*data){
	(void)data;
	struct bt_profile*p=conn->profile;
	if(!p)return 0;
	l2cap_chan_unlisten(conn,p);
	p->closing=true;raw_reply(p,NULL,0,ENODEV);
	cancel_work_sync(&p->input_work);skb_queue_purge(&p->input_queue);
	if(p->hid){hid_destroy_device(p->hid);p->hid=NULL;}
	struct l2cap_chan*channels[]={p->sdp,p->control,p->interrupt};
	for(unsigned i=0;i<ARRAY_SIZE(channels);i++)if(channels[i]){l2cap_chan_close(channels[i]);l2cap_chan_put(channels[i]);}
	mutex_lock_uninterruptible(&p->request_lock);mutex_unlock(&p->request_lock);
	destroy_workqueue(p->input_wq);
	__atomic_store_n(&conn->profile,NULL,__ATOMIC_RELEASE);free(p);
	return 0;
}

void bt_profile_close(struct hci_conn*conn){(void)hci_conn_call(conn,close_owner,NULL);}
