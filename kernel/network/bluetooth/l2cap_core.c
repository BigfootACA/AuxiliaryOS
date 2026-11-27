/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/l2cap.h>

#ifdef CONFIG_FULL_SELFTEST
static int l2cap_test_connect_error;

void l2cap_chan_test_fail_next_connect(int error){
	__atomic_store_n(&l2cap_test_connect_error,error?:EIO,__ATOMIC_RELEASE);
}
#endif

static uint8_t next_ident(struct l2cap_conn*conn){if(!++conn->ident)conn->ident++;return conn->ident;}

int l2cap_send(struct hci_conn*conn,uint16_t cid,const void*data,unsigned len){
	if(!conn||(!data&&len)||len>L2CAP_MAX_MTU||!cid)return EINVAL;
	struct sk_buff*skb=bt_skb_alloc(len+4,GFP_KERNEL);
	if(!skb)return ENOMEM;
	uint8_t*p=skb_put(skb,4);
	bt_put_le16(p,len);bt_put_le16(p+2,cid);
	skb_put_data(skb,data,len);
	int r=hci_send_acl(conn,skb->data,skb->len);
	kfree_skb(skb);
	return r;
}

static int send_cmd(struct hci_conn*conn,uint8_t code,uint8_t ident,const void*data,unsigned len){
	if(len>64||!ident)return EINVAL;
	uint8_t packet[68]={code,ident};
	bt_put_le16(packet+2,len);
	memcpy(packet+4,data,len);
	return l2cap_send(conn,conn->le?L2CAP_CID_LE_SIGNALING:L2CAP_CID_SIGNALING,packet,len+4);
}

static void chan_release(struct kref*ref){
	struct l2cap_chan*chan=container_of(ref,struct l2cap_chan,ref);
	if(chan->ops&&chan->ops->release)chan->ops->release(chan);
	hci_conn_put(chan->hcon);
	free(chan);
}

void l2cap_chan_put(struct l2cap_chan*chan){if(chan)kref_put(&chan->ref,chan_release);}

static struct l2cap_chan*find_chan(struct l2cap_conn*conn,uint16_t cid){
	for(struct l2cap_chan*c=conn->channels;c;c=c->next)if(c->scid==cid)return c;
	return NULL;
}

static void unlink_chan(struct l2cap_chan*chan){
	struct l2cap_chan**at=&chan->hcon->l2cap->channels;
	while(*at&&*at!=chan)at=&(*at)->next;
	if(*at){*at=chan->next;chan->next=NULL;chan->listed=false;chan->hcon->l2cap->count--;}
	chan->state=L2CAP_CLOSED;
}

int l2cap_conn_add(struct hci_conn*conn){
	struct l2cap_conn*l=zalloc(sizeof(*l));
	if(!l)return ENOMEM;
	mutex_init(&l->lock,"l2cap-connection");
	conn->l2cap=l;
	return 0;
}

void l2cap_conn_del(struct hci_conn*conn){
	struct l2cap_conn*l=conn->l2cap;
	if(!l||mutex_lock(&l->lock))return;
	l->closed=true;
	struct l2cap_chan*channels=l->channels;
	l->channels=NULL;l->count=0;
	kfree_skb(l->rx_skb);l->rx_skb=NULL;l->rx_len=0;
	for(struct l2cap_chan*c=channels;c;c=c->next){c->state=L2CAP_CLOSED;c->listed=false;}
	mutex_unlock(&l->lock);
	while(channels){
		struct l2cap_chan*c=channels;
		channels=c->next;c->next=NULL;
		if(c->ops&&c->ops->state_change)c->ops->state_change(c,ENOTCONN);
		l2cap_chan_put(c);
	}
}

void l2cap_conn_free(struct hci_conn*conn){
	if(conn->l2cap){assert(!conn->l2cap->channels);kfree_skb(conn->l2cap->rx_skb);free(conn->l2cap);}
}

struct l2cap_chan*l2cap_chan_connect(struct hci_conn*conn,uint16_t psm,const struct l2cap_ops*ops,void*data){
	int r=EINVAL;
	if(!conn||conn->le||!psm||!(psm&1)||(psm&0x100)||!ops)goto fail;
	struct l2cap_chan*c=zalloc(sizeof(*c));
	if(!c){r=ENOMEM;goto fail;}
	c->hcon=conn;c->psm=psm;c->ops=ops;c->data=data;
	c->imtu=L2CAP_MAX_MTU;c->omtu=L2CAP_DEFAULT_MTU;
	kref_init(&c->ref);kref_get(&conn->ref);
#ifdef CONFIG_FULL_SELFTEST
	r=__atomic_exchange_n(&l2cap_test_connect_error,0,__ATOMIC_ACQ_REL);
	if(r)goto release;
#endif
	struct l2cap_conn*l=conn->l2cap;
	if((r=mutex_lock(&l->lock)))goto release;
	if(l->closed||l->count==16){r=l->closed?ENOTCONN:ENOSPC;goto unlock;}
	c->scid=0x40;
	while(find_chan(l,c->scid))c->scid++;
	c->ident=next_ident(l);c->state=L2CAP_CONNECTING;
	uint8_t req[4];
	bt_put_le16(req,psm);bt_put_le16(req+2,c->scid);
	r=send_cmd(conn,2,c->ident,req,sizeof(req));
	if(!r){c->next=l->channels;l->channels=c;l->count++;c->listed=true;kref_get(&c->ref);}
unlock:
	mutex_unlock(&l->lock);
	if(!r)return c;
release:
	l2cap_chan_put(c);
fail:
	errno=r;
	return NULL;
}

int l2cap_chan_send(struct l2cap_chan*c,const void*data,unsigned len){
	if(!c)return EINVAL;
	struct l2cap_conn*l=c->hcon->l2cap;
	int r=mutex_lock(&l->lock);
	if(r)return r;
	r=c->state!=L2CAP_CONNECTED?ENOTCONN:len>c->omtu?EMSGSIZE:l2cap_send(c->hcon,c->dcid,data,len);
	mutex_unlock(&l->lock);
	return r;
}

int l2cap_chan_close(struct l2cap_chan*c){
	if(!c)return EINVAL;
	struct l2cap_conn*l=c->hcon->l2cap;
	int r=mutex_lock(&l->lock);
	if(r)return r;
	bool listed=c->listed;
	if(listed){
		if(c->dcid){
			uint8_t req[4];
			bt_put_le16(req,c->dcid);bt_put_le16(req+2,c->scid);
			r=send_cmd(c->hcon,6,next_ident(l),req,4);
		}
		unlink_chan(c);
	}
	mutex_unlock(&l->lock);
	if(listed)l2cap_chan_put(c);
	return r;
}

static int config_request(struct l2cap_chan*c){
	uint8_t req[8]={0};
	bt_put_le16(req,c->dcid);req[4]=1;req[5]=2;bt_put_le16(req+6,c->imtu);
	c->config_ident=next_ident(c->hcon->l2cap);
	return send_cmd(c->hcon,4,c->config_ident,req,8);
}

int l2cap_chan_listen(struct hci_conn*conn,uint16_t psm,const struct l2cap_ops*ops,void*data){
	if(!conn||conn->le||!ops||!ops->accept||!(psm&1)||(psm&0x100))return EINVAL;
	struct l2cap_conn*l=conn->l2cap;
	int r=mutex_lock(&l->lock);
	if(r)return r;
	r=ENOSPC;
	for(unsigned i=0;i<ARRAY_SIZE(l->listeners);i++)if(l->listeners[i].psm==psm){r=EADDRINUSE;goto done;}
	for(unsigned i=0;i<ARRAY_SIZE(l->listeners);i++)if(!l->listeners[i].psm){
		l->listeners[i].psm=psm;l->listeners[i].ops=ops;l->listeners[i].data=data;r=0;break;
	}
done:
	mutex_unlock(&l->lock);return r;
}

void l2cap_chan_unlisten(struct hci_conn*conn,void*data){
	struct l2cap_conn*l=conn->l2cap;
	mutex_lock_uninterruptible(&l->lock);
	for(unsigned i=0;i<ARRAY_SIZE(l->listeners);i++)if(l->listeners[i].data==data)memset(&l->listeners[i],0,sizeof(l->listeners[i]));
	mutex_unlock(&l->lock);
}

static bool signal_cmd(struct hci_conn*conn,uint8_t code,uint8_t ident,const uint8_t*p,unsigned len){
	struct l2cap_conn*l=conn->l2cap;
	struct l2cap_chan*c=NULL;
	uint8_t reply[20]={0};
	bool notify=false,remove=false;
	int error=0;
	if(!ident)return false;
	if(code==2&&len==4&&!conn->le&&l->incoming)l->incoming(conn,bt_get_le16(p));
	if(mutex_lock(&l->lock))return false;
	if(l->closed){mutex_unlock(&l->lock);return true;}
	switch(code){
		case 1:
			if(len<2){error=EPROTO;break;}
			for(c=l->channels;c;c=c->next)if(c->ident==ident||c->config_ident==ident)break;
			if(c){notify=remove=true;error=ECONNREFUSED;}
			break;
		case 2:
			if(conn->le||len!=4){error=EPROTO;break;}
			{
				unsigned result=2;uint16_t dcid=bt_get_le16(p+2),psm=bt_get_le16(p);
				for(unsigned i=0;i<ARRAY_SIZE(l->listeners);i++)if(l->listeners[i].psm==psm){
					if(!conn->encrypted||(conn->require_mitm&&!conn->authenticated)){result=3;break;}
					bool used=false;
					for(struct l2cap_chan*at=l->channels;at;at=at->next)if(at->dcid==dcid)used=true;
					if(dcid<0x40||used||l->count==16){result=4;break;}
					c=zalloc(sizeof(*c));
					if(!c){result=4;break;}
					c->hcon=conn;c->psm=psm;c->ops=l->listeners[i].ops;c->data=l->listeners[i].data;
					c->dcid=dcid;c->scid=0x40;c->imtu=L2CAP_MAX_MTU;c->omtu=L2CAP_DEFAULT_MTU;c->state=L2CAP_CONFIG;
					while(find_chan(l,c->scid))c->scid++;
					kref_init(&c->ref);kref_get(&conn->ref);
					if(c->ops->accept(c)){l2cap_chan_put(c);c=NULL;result=4;break;}
					c->next=l->channels;l->channels=c;l->count++;c->listed=true;kref_get(&c->ref);
					bt_put_le16(reply,c->scid);result=0;break;
				}
				bt_put_le16(reply+2,dcid);bt_put_le16(reply+4,result);
				error=send_cmd(conn,3,ident,reply,8);
				if(c){if(!error)error=config_request(c);if(error)notify=remove=true;}
			}
			break;
		case 3:
			if(conn->le||len!=8){error=EPROTO;break;}
			c=find_chan(l,bt_get_le16(p+2));
			if(!c||c->ident!=ident||c->state!=L2CAP_CONNECTING)break;
			if(bt_get_le16(p+4)==1)break;
			if(bt_get_le16(p+4)||bt_get_le16(p)<0x40){error=ECONNREFUSED;notify=remove=true;break;}
			c->dcid=bt_get_le16(p);c->state=L2CAP_CONFIG;
			if((error=config_request(c)))notify=remove=true;
			break;
		case 4:
			if(conn->le||len<4){error=EPROTO;break;}
			c=find_chan(l,bt_get_le16(p));
			if(!c||c->state!=L2CAP_CONFIG)break;
			bt_put_le16(reply,c->dcid);
			if(bt_get_le16(p+2)){bt_put_le16(reply+4,2);send_cmd(conn,5,ident,reply,6);break;}
			for(unsigned off=4;off<len;){
				if(len-off<2||p[off+1]>len-off-2){error=EPROTO;break;}
				unsigned type=p[off]&0x7f,size=p[off+1];
				if(type==1){
					if(size!=2){error=EPROTO;break;}
					unsigned mtu=bt_get_le16(p+off+2);
					if(mtu<48){error=EMSGSIZE;break;}
					c->omtu=MIN(mtu,L2CAP_MAX_MTU);
				}else if(type==4){
					if(size!=9||p[off+2]){error=ENOTSUP;break;}
				}else if(type!=2&&!(p[off]&0x80)){error=ENOTSUP;break;}
				off+=size+2;
			}
			bt_put_le16(reply+4,error?2:0);
			send_cmd(conn,5,ident,reply,6);
			if(error){notify=remove=true;break;}
			c->remote_config=true;
			notify=c->local_config;
			break;
		case 5:
			if(conn->le||len<6){error=EPROTO;break;}
			c=find_chan(l,bt_get_le16(p));
			if(!c||c->config_ident!=ident||c->state!=L2CAP_CONFIG)break;
			if(bt_get_le16(p+2)||bt_get_le16(p+4)){error=ECONNREFUSED;notify=remove=true;break;}
			c->local_config=true;
			notify=c->remote_config;
			break;
		case 6:case 7:
			if(conn->le||len!=4){error=EPROTO;break;}
			c=find_chan(l,bt_get_le16(p+(code==6?0:2)));
			if(!c||c->dcid!=bt_get_le16(p+(code==6?2:0)))break;
			if(code==6)send_cmd(conn,7,ident,p,4);
			notify=remove=true;error=ENOTCONN;
			break;
		case 8:
			if(!conn->le&&len<=64)send_cmd(conn,9,ident,p,len);
			break;
		case 10:
			if(conn->le||len!=2){error=EPROTO;break;}
			memcpy(reply,p,2);
			if(bt_get_le16(p)==2){reply[4]=0x80;send_cmd(conn,11,ident,reply,8);}
			else if(bt_get_le16(p)==3){reply[4]=2;send_cmd(conn,11,ident,reply,12);}
			else{reply[2]=1;send_cmd(conn,11,ident,reply,4);}
			break;
		default:
			send_cmd(conn,1,ident,reply,2);
			break;
	}
	if(c&&notify){
		kref_get(&c->ref);
		if(remove)unlink_chan(c);
		else c->state=L2CAP_CONNECTED;
	}
	mutex_unlock(&l->lock);
	if(c&&notify){
		if(c->ops&&c->ops->state_change)c->ops->state_change(c,error);
		if(remove)l2cap_chan_put(c);
		l2cap_chan_put(c);
	}
	return error!=EPROTO;
}

static void dispatch(struct hci_conn*conn,struct sk_buff*skb){
	uint16_t cid=bt_get_le16(skb->data+2);
	skb_pull(skb,4);
	if(cid==(conn->le?L2CAP_CID_LE_SIGNALING:L2CAP_CID_SIGNALING)){
		unsigned offset=0;
		while(offset<skb->len){
			if(skb->len-offset<4)goto malformed;
			uint8_t*p=skb->data+offset;
			unsigned len=bt_get_le16(p+2);
			if(len>skb->len-offset-4||!p[1])goto malformed;
			offset+=4+len;
		}
		for(offset=0;offset<skb->len;){
			uint8_t*p=skb->data+offset;
			unsigned len=bt_get_le16(p+2);
			if(!signal_cmd(conn,p[0],p[1],p+4,len))goto malformed;
			offset+=4+len;
		}
	}else if(conn->le&&(cid==L2CAP_CID_ATT||cid==L2CAP_CID_SMP)){
		if(conn->l2cap->fixed_recv){conn->l2cap->fixed_recv(conn,cid,skb);return;}
	}else{
		struct l2cap_conn*l=conn->l2cap;
		if(mutex_lock(&l->lock))goto done;
		struct l2cap_chan*c=find_chan(l,cid);
		if(c&&c->state==L2CAP_CONNECTED&&skb->len<=c->imtu)kref_get(&c->ref);
		else c=NULL;
		mutex_unlock(&l->lock);
		if(c){
			if(c->ops&&c->ops->recv){c->ops->recv(c,skb);skb=NULL;}
			l2cap_chan_put(c);
		}
	}
done:
	kfree_skb(skb);
	return;
malformed:
	__atomic_add_fetch(&conn->hdev->malformed,1,__ATOMIC_RELAXED);
	goto done;
}

void l2cap_recv_acldata(struct hci_conn*conn,struct sk_buff*skb){
	struct hci_dev*hdev=conn->hdev;
	if(skb->len<4)goto malformed;
	unsigned flags=bt_get_le16(skb->data),len=bt_get_le16(skb->data+2),pb=(flags>>12)&3;
	if(len!=skb->len-4||(flags&0xc000)||pb==3||(flags&0x0fff)!=conn->handle)goto malformed;
	skb_pull(skb,4);
	struct l2cap_conn*l=conn->l2cap;
	struct sk_buff*complete=NULL;
	bool bad=false;
	if(mutex_lock(&l->lock)){kfree_skb(skb);return;}
	if(conn->closed||l->closed)goto unlock;
	if(pb!=1){
		if(l->rx_skb){kfree_skb(l->rx_skb);l->rx_skb=NULL;bad=true;}
		if(skb->len<4){bad=true;goto unlock;}
		l->rx_len=bt_get_le16(skb->data)+4U;
		if(l->rx_len>L2CAP_MAX_MTU+4||l->rx_len<skb->len){bad=true;goto unlock;}
		if(l->rx_len==skb->len){complete=skb;skb=NULL;}
		else{
			l->rx_skb=bt_skb_alloc(l->rx_len,GFP_KERNEL);
			if(l->rx_skb)skb_put_data(l->rx_skb,skb->data,skb->len);
		}
	}else{
		if(!l->rx_skb||!skb->len||skb->len>l->rx_len-l->rx_skb->len){
			kfree_skb(l->rx_skb);l->rx_skb=NULL;bad=true;goto unlock;
		}
		skb_put_data(l->rx_skb,skb->data,skb->len);
		if(l->rx_skb->len==l->rx_len){complete=l->rx_skb;l->rx_skb=NULL;}
	}
unlock:
	mutex_unlock(&l->lock);
	if(bad)__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);
	if(complete){if(conn->closed)kfree_skb(complete);else dispatch(conn,complete);}
	kfree_skb(skb);
	return;
malformed:
	__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);
	kfree_skb(skb);
}
