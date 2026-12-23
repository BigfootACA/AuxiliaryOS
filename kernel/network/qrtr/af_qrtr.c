/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "qrtr"
#include"qrtr.h"
#include<kernel/core/log.h>

mutex qrtr_lock=mutex_initiator("qrtr");
qrtr_node*qrtr_nodes;
qrtr_server*qrtr_local_servers;
static unsigned qrtr_num_nodes;
static unsigned qrtr_num_local_servers;
static DEFINE_IDR(qrtr_ports);

static void qrtr_ref_done(struct kref*ref){
	qrtr_ref*r=container_of(ref,qrtr_ref,ref);
	complete_all(&r->done);
}

static void qrtr_ref_init(qrtr_ref*ref){
	kref_init(&ref->ref);
	completion_init(&ref->done,"qrtr-drain");
}

static void qrtr_ref_put(qrtr_ref*ref){
	kref_put(&ref->ref,qrtr_ref_done);
}

static void qrtr_ref_drain(qrtr_ref*ref){
	qrtr_ref_put(ref);
	while(wait_for_completion(&ref->done)==EINTR){}
}

static uint32_t qrtr_get32(const uint8_t*p){
	uint32_t value;
	memcpy(&value,p,sizeof(value));
	return le32toh(value);
}

static uint32_t qrtr_get16(const uint8_t*p){
	return (uint32_t)p[0]|((uint32_t)p[1]<<8);
}

static void qrtr_put32(uint8_t*p,uint32_t value){
	value=htole32(value);
	memcpy(p,&value,sizeof(value));
}

static qrtr_node*qrtr_find_node(uint32_t nid){
	for(qrtr_node*node=qrtr_nodes;node;node=node->next)if(node->nid==nid)return node;
	return NULL;
}

static int qrtr_node_xmit(qrtr_node*node,unsigned type,const qrtr_address*from,const qrtr_address*to,
	const void*data,size_t len,bool confirm){
	struct sk_buff*skb;
	uint8_t*p;
	size_t padded=(len+3)&~(size_t)3;
	if(!(skb=alloc_skb(32+padded,GFP_KERNEL)))return ENOMEM;
	p=skb_put_zero(skb,32+padded);
	qrtr_put32(p,1);
	qrtr_put32(p+4,type);
	qrtr_put32(p+8,from->node);
	qrtr_put32(p+12,from->port);
	qrtr_put32(p+16,confirm);
	qrtr_put32(p+20,len);
	qrtr_put32(p+24,to->node);
	qrtr_put32(p+28,to->port);
	memcpy(p+32,data,len);
	return node->ep->xmit(node->ep,skb);
}

static int qrtr_hello(qrtr_node*node){
	qrtr_address from={QRTR_LOCAL_NODE,QRTR_PORT_CTRL},to={node->nid,QRTR_PORT_CTRL};
	qrtr_ctrl_pkt pkt={.cmd=htole32(QRTR_TYPE_HELLO)};
	return qrtr_node_xmit(node,QRTR_TYPE_HELLO,&from,&to,&pkt,sizeof(pkt),false);
}

static void qrtr_send_server_ctrl(qrtr_node*node,unsigned type,const qrtr_service*svc){
	qrtr_address from={QRTR_LOCAL_NODE,QRTR_PORT_CTRL},to={node->nid,QRTR_PORT_CTRL};
	qrtr_ctrl_pkt pkt={
		.cmd=htole32(type),
		.server={
			.service=htole32(svc->service),
			.instance=htole32((svc->instance<<8)|(svc->version&0xffU)),
			.node=htole32(svc->address.node),
			.port=htole32(svc->address.port),
		},
	};
	(void)qrtr_node_xmit(node,type,&from,&to,&pkt,sizeof(pkt),false);
}

static void qrtr_announce_local_servers(qrtr_node*node,uint32_t filter_svc,uint32_t filter_inst){
	qrtr_service*list=NULL;
	unsigned count=0;
	if(mutex_lock(&qrtr_lock))return;
	if(qrtr_num_local_servers)list=calloc(qrtr_num_local_servers,sizeof(*list));
	if(list)for(qrtr_server*s=qrtr_local_servers;s;s=s->next){
		uint32_t combined=(s->service.instance<<8)|(s->service.version&0xffU);
		if((filter_svc&&s->service.service!=filter_svc)||
			(filter_inst&&combined!=filter_inst))continue;
		list[count++]=s->service;
	}
	mutex_unlock(&qrtr_lock);
	for(unsigned i=0;i<count;i++)
		qrtr_send_server_ctrl(node,QRTR_TYPE_NEW_SERVER,&list[i]);
	free(list);
}

static void qrtr_broadcast_server_ctrl(unsigned type,const qrtr_service*svc){
	qrtr_node**nodes;
	unsigned count=0;
	nodes=calloc(QRTR_MAX_NODES,sizeof(*nodes));
	if(!nodes)return;
	(void)mutex_lock_uninterruptible(&qrtr_lock);
	for(qrtr_node*n=qrtr_nodes;n;n=n->next)if(n->hello&&count<QRTR_MAX_NODES){
		kref_get(&n->ref.ref);
		nodes[count++]=n;
	}
	mutex_unlock(&qrtr_lock);
	for(unsigned i=0;i<count;i++){
		qrtr_send_server_ctrl(nodes[i],type,svc);
		qrtr_ref_put(&nodes[i]->ref);
	}
	free(nodes);
}

int qrtr_endpoint_register(qrtr_endpoint*ep,uint32_t nid){
	qrtr_node*node;
	int r;
	if(!ep||!ep->xmit||ep->node||nid==QRTR_LOCAL_NODE||nid==QRTR_PORT_CTRL)return EINVAL;
	if(!(node=zalloc(sizeof(*node))))return ENOMEM;
	qrtr_ref_init(&node->ref);
	node->ep=ep;
	node->nid=nid;
	if((r=mutex_lock(&qrtr_lock))){free(node);return r;}
	if(qrtr_num_nodes==QRTR_MAX_NODES)r=ENOSPC;
	else if(nid!=QRTR_EP_NID_AUTO&&qrtr_find_node(nid))r=EEXIST;
	else{
		node->next=qrtr_nodes;
		qrtr_nodes=node;
		qrtr_num_nodes++;
		ep->node=node;
	}
	mutex_unlock(&qrtr_lock);
	if(r)free(node);
	return r;
}

static void qrtr_notify_node_down(uint32_t node){
	int id=0;
	for(;;){
		qrtr_client*client;
		qrtr_node_down_fn callback;
		void*priv;
		(void)mutex_lock_uninterruptible(&qrtr_lock);
		client=idr_get_next(&qrtr_ports,&id);
		if(!client){
			mutex_unlock(&qrtr_lock);
			break;
		}
		id++;
		callback=client->node_down;
		priv=client->node_down_priv;
		if(callback)kref_get(&client->ref.ref);
		mutex_unlock(&qrtr_lock);
		if(callback){
			callback(priv,node);
			qrtr_ref_put(&client->ref);
		}
	}
}

void qrtr_endpoint_unregister(qrtr_endpoint*ep){
	qrtr_node*node,**at;
	bool notify=false;
	uint32_t nid=0;
	if(!ep)return;
	(void)mutex_lock_uninterruptible(&qrtr_lock);
	node=ep->node;
	if(!node){mutex_unlock(&qrtr_lock);return;}
	for(at=&qrtr_nodes;*at&&*at!=node;at=&(*at)->next){}
	if(*at)*at=node->next;
	qrtr_num_nodes--;
	ep->node=NULL;
	notify=node->hello;
	nid=node->nid;
	mutex_unlock(&qrtr_lock);
	qrtr_ref_drain(&node->ref);
	qrtr_ns_remove(node);
	while(node->flows){qrtr_flow*flow=node->flows;node->flows=flow->next;free(flow);}
	free(node);
	if(notify)qrtr_notify_node_down(nid);
}

int qrtr_endpoint_hello(qrtr_endpoint*ep){
	qrtr_node*node;
	int r;
	if(!ep)return EINVAL;
	if((r=mutex_lock(&qrtr_lock)))return r;
	node=ep->node;
	if(node){kref_get(&node->ref.ref);node->hello=true;}
	mutex_unlock(&qrtr_lock);
	if(!node)return ENODEV;
	r=qrtr_hello(node);
	qrtr_ref_put(&node->ref);
	return r;
}

int qrtr_client_open(qrtr_client**out,qrtr_receive_fn receive,void*priv){
	qrtr_client*client;
	int id,r;
	if(!out)return EINVAL;
	*out=NULL;
	if(!receive)return EINVAL;
	if(!(client=zalloc(sizeof(*client))))return ENOMEM;
	qrtr_ref_init(&client->ref);
	client->receive=receive,client->priv=priv;
	if((r=mutex_lock(&qrtr_lock))){free(client);return r;}
	id=idr_alloc_cyclic(&qrtr_ports,client,0x4000,0x8000,GFP_KERNEL);
	if(id>=0)client->address=(qrtr_address){QRTR_LOCAL_NODE,id};
	mutex_unlock(&qrtr_lock);
	if(id<0){free(client);return -id;}
	*out=client;
	return 0;
}

void qrtr_client_close(qrtr_client*client){
	qrtr_node**nodes;
	qrtr_service*removed=NULL;
	unsigned count=0,removed_count=0;
	if(!client)return;
	nodes=calloc(QRTR_MAX_NODES,sizeof(*nodes));
	(void)mutex_lock_uninterruptible(&qrtr_lock);
	idr_remove(&qrtr_ports,client->address.port);
	if(qrtr_num_local_servers)removed=calloc(qrtr_num_local_servers,sizeof(*removed));
	for(qrtr_server**at=&qrtr_local_servers;*at;){
		if((*at)->service.address.port==client->address.port){
			qrtr_server*s=*at;
			*at=s->next;
			qrtr_num_local_servers--;
			if(removed)removed[removed_count++]=s->service;
			free(s);
		}else at=&(*at)->next;
	}
	if(nodes)for(qrtr_node*node=qrtr_nodes;node;node=node->next){
		kref_get(&node->ref.ref);
		nodes[count++]=node;
	}
	mutex_unlock(&qrtr_lock);
	qrtr_ref_drain(&client->ref);
	for(unsigned i=0;i<count;i++){
		for(unsigned j=0;j<removed_count;j++)
			qrtr_send_server_ctrl(nodes[i],QRTR_TYPE_DEL_SERVER,&removed[j]);
		qrtr_address from={QRTR_LOCAL_NODE,QRTR_PORT_CTRL},to={nodes[i]->nid,QRTR_PORT_CTRL};
		qrtr_ctrl_pkt pkt={
			.cmd=htole32(QRTR_TYPE_DEL_CLIENT),
			.client={htole32(QRTR_LOCAL_NODE),htole32(client->address.port)},
		};
		(void)qrtr_node_xmit(nodes[i],QRTR_TYPE_DEL_CLIENT,&from,&to,&pkt,sizeof(pkt),false);
		qrtr_ref_put(&nodes[i]->ref);
	}
	free(removed);
	free(nodes);
	free(client);
}

int qrtr_client_set_node_down(
	qrtr_client*client,qrtr_node_down_fn callback,void*priv
){
	if(!client)return EINVAL;
	(void)mutex_lock_uninterruptible(&qrtr_lock);
	client->node_down=callback;
	client->node_down_priv=priv;
	mutex_unlock(&qrtr_lock);
	return 0;
}

int qrtr_server_publish(qrtr_client*client,uint32_t service,uint32_t version,uint32_t instance){
	uint32_t combined;
	qrtr_service svc;
	qrtr_server*s;
	int r=0;
	if(!client||!service)return EINVAL;
	combined=version|(instance<<8);
	svc=(qrtr_service){
		.service=service,
		.version=combined&0xffU,
		.instance=combined>>8,
		.address=client->address,
	};
	if((r=mutex_lock(&qrtr_lock)))return r;
	for(s=qrtr_local_servers;s;s=s->next)
		if(s->service.address.port==svc.address.port&&
			s->service.service==svc.service&&
			s->service.version==svc.version&&
			s->service.instance==svc.instance){
			mutex_unlock(&qrtr_lock);
			return EEXIST;
		}
	if(qrtr_num_local_servers>=QRTR_MAX_SERVERS){mutex_unlock(&qrtr_lock);return ENOSPC;}
	if(!(s=zalloc(sizeof(*s)))){mutex_unlock(&qrtr_lock);return ENOMEM;}
	s->service=svc;
	s->next=qrtr_local_servers;
	qrtr_local_servers=s;
	qrtr_num_local_servers++;
	mutex_unlock(&qrtr_lock);
	qrtr_broadcast_server_ctrl(QRTR_TYPE_NEW_SERVER,&svc);
	log_debug("publish local svc=%#x ver=%u inst=%u port=%u",
		svc.service,svc.version,svc.instance,svc.address.port);
	return 0;
}

int qrtr_server_unpublish(qrtr_client*client,uint32_t service,uint32_t version,uint32_t instance){
	uint32_t combined;
	qrtr_service svc={0};
	bool found=false;
	int r;
	if(!client||!service)return EINVAL;
	combined=version|(instance<<8);
	if((r=mutex_lock(&qrtr_lock)))return r;
	for(qrtr_server**at=&qrtr_local_servers;*at;at=&(*at)->next)
		if((*at)->service.address.port==client->address.port&&
			(*at)->service.service==service&&
			(*at)->service.version==(combined&0xffU)&&
			(*at)->service.instance==(combined>>8)){
			qrtr_server*s=*at;
			svc=s->service;
			*at=s->next;
			qrtr_num_local_servers--;
			free(s);
			found=true;
			break;
		}
	mutex_unlock(&qrtr_lock);
	if(!found)return ENOENT;
	qrtr_broadcast_server_ctrl(QRTR_TYPE_DEL_SERVER,&svc);
	return 0;
}

qrtr_address qrtr_client_address(const qrtr_client*client){
	return client?client->address:(qrtr_address){0};
}

int qrtr_send(qrtr_client*client,const qrtr_address*dest,const void*data,size_t len){
	qrtr_node*node;
	qrtr_flow*flow;
	bool confirm,reserved;
	uint64_t generation;
	int r;
	if(!client||!dest||!data||!len||len>QRTR_MAX_PAYLOAD||dest->port>=QRTR_PORT_CTRL)return EINVAL;
	if((r=mutex_lock(&qrtr_lock)))return r;
	if(dest->node==QRTR_LOCAL_NODE){
		qrtr_client*target=idr_find(&qrtr_ports,dest->port);
		if(!target){mutex_unlock(&qrtr_lock);return ENOENT;}
		kref_get(&target->ref.ref);
		mutex_unlock(&qrtr_lock);
		target->receive(target->priv,&client->address,data,len);
		qrtr_ref_put(&target->ref);
		return 0;
	}
	node=qrtr_find_node(dest->node);
	if(!node){mutex_unlock(&qrtr_lock);return ENODEV;}
	for(flow=node->flows;flow&&flow->port!=dest->port;flow=flow->next){}
	if(!flow){
		if(node->num_flows==QRTR_MAX_FLOWS){mutex_unlock(&qrtr_lock);return ENOSPC;}
		if(!(flow=zalloc(sizeof(*flow)))){mutex_unlock(&qrtr_lock);return ENOMEM;}
		flow->port=dest->port;
		flow->next=node->flows;
		node->flows=flow;
		node->num_flows++;
	}
	if(flow->pending>=10&&!flow->retry){mutex_unlock(&qrtr_lock);return EAGAIN;}
	reserved=!flow->retry;
	confirm=flow->retry||(reserved&&++flow->pending==5);
	flow->retry=false;
	generation=flow->generation;
	kref_get(&node->ref.ref);
	kref_get(&client->ref.ref);
	mutex_unlock(&qrtr_lock);
	r=qrtr_node_xmit(node,QRTR_TYPE_DATA,&client->address,dest,data,len,confirm);
	if(r){
		(void)mutex_lock_uninterruptible(&qrtr_lock);
		if(flow->generation==generation){
			if(reserved&&flow->pending)flow->pending--;
			flow->retry=true;
		}
		mutex_unlock(&qrtr_lock);
	}
	qrtr_ref_put(&node->ref);
	qrtr_ref_put(&client->ref);
	return r;
}

int qrtr_endpoint_post(qrtr_endpoint*ep,const void*data,size_t len){
	const uint8_t*p=data;
	qrtr_address from,to;
	qrtr_node*node;
	qrtr_client*client=NULL;
	qrtr_ctrl_pkt pkt;
	size_t header,size;
	unsigned type;
	bool confirm,hello=false,announce=false,lookup=false;
	uint32_t lookup_svc=0,lookup_inst=0;
	uint32_t down_node=0;
	bool notify_down=false;
	int r;
	if(!ep||!data||len<16||(len&3))return EINVAL;
	if(p[0]==1){
		if(len<32||qrtr_get32(p)!=1)return EBADMSG;
		header=32,type=qrtr_get32(p+4);
		from=(qrtr_address){qrtr_get32(p+8),qrtr_get32(p+12)};
		to=(qrtr_address){qrtr_get32(p+24),qrtr_get32(p+28)};
		confirm=qrtr_get32(p+16)!=0;
		size=qrtr_get32(p+20);
	}else if(p[0]==3){
		header=16+p[3],type=p[1],confirm=p[2]&1;
		size=qrtr_get32(p+4);
		from=(qrtr_address){qrtr_get16(p+8),qrtr_get16(p+10)};
		to=(qrtr_address){qrtr_get16(p+12),qrtr_get16(p+14)};
		if(from.port==0xfffe)from.port=QRTR_PORT_CTRL;
		if(to.node==0xffff)to.node=QRTR_NODE_BCAST;
		if(to.port==0xfffe)to.port=QRTR_PORT_CTRL;
	}else return EPROTONOSUPPORT;
	if(to.port==0xffff)to.port=QRTR_PORT_CTRL;
	if(!size||size>QRTR_MAX_PAYLOAD||header>len||len-header!=((size+3)&~(size_t)3)||
		!type||type>QRTR_TYPE_DEL_LOOKUP||from.node==QRTR_LOCAL_NODE||from.node>=QRTR_PORT_CTRL||
		(to.node!=QRTR_LOCAL_NODE&&to.node!=QRTR_NODE_BCAST)){
		log_debug("drop hdr ver=%u type=%u from=%u:%u to=%u:%u size=%zu hdr=%zu len=%zu",
			p[0],type,from.node,from.port,to.node,to.port,size,header,len);
		return EBADMSG;
	}
	if(type!=QRTR_TYPE_DATA){
		size_t min_size=(type==QRTR_TYPE_NEW_SERVER||type==QRTR_TYPE_DEL_SERVER||
			type==QRTR_TYPE_DEL_CLIENT||type==QRTR_TYPE_RESUME_TX)?sizeof(pkt):sizeof(pkt.cmd);
		if(size<min_size||(to.port!=QRTR_PORT_CTRL&&type!=QRTR_TYPE_RESUME_TX)){
			log_debug("drop ctrl type=%u from=%u:%u to=%u:%u size=%zu min=%zu",
				type,from.node,from.port,to.node,to.port,size,min_size);
			return EBADMSG;
		}
		memzero(&pkt,sizeof(pkt));
		memcpy(&pkt,p+header,MIN(size,sizeof(pkt)));
		if(le32toh(pkt.cmd)!=type){
			log_debug("drop ctrl cmd=%u != type=%u",le32toh(pkt.cmd),type);
			return EBADMSG;
		}
	}
	if((r=mutex_lock(&qrtr_lock)))return r;
	node=ep->node;
	if(!node){r=ENODEV;goto unlock;}
	if(node->nid==QRTR_EP_NID_AUTO){
		if(qrtr_find_node(from.node)){r=EEXIST;goto unlock;}
		node->nid=from.node;
		log_debug("learned endpoint node=%u",node->nid);
	}
	if(node->nid!=from.node){
		log_debug("drop mismatch node=%u from=%u:%u type=%u",node->nid,from.node,from.port,type);
		r=EBADMSG;goto unlock;
	}
	kref_get(&node->ref.ref);
	r=0;
	if(type==QRTR_TYPE_DATA){
		client=idr_find(&qrtr_ports,to.port);
		if(client)kref_get(&client->ref.ref);
		else r=ENOENT;
	}else if(type==QRTR_TYPE_RESUME_TX){
		if(le32toh(pkt.client.node)!=node->nid)r=EBADMSG;
		else for(qrtr_flow*f=node->flows;f;f=f->next)
			if(f->port==le32toh(pkt.client.port)){
				f->pending=0,f->retry=false,f->generation++;
			}
	}else if(type==QRTR_TYPE_HELLO){
		hello=!node->hello;
		node->hello=true;
		announce=true;
	}else if(type==QRTR_TYPE_NEW_LOOKUP){
		lookup=true;
		lookup_svc=le32toh(pkt.server.service);
		lookup_inst=le32toh(pkt.server.instance);
		log_debug("new lookup from=%u:%u svc=%#x inst=%#x",
			from.node,from.port,lookup_svc,lookup_inst);
	}else{
		bool was_online=node->hello;
		r=qrtr_ns_message(node,type,&pkt);
		if(type==QRTR_TYPE_EXIT)node->hello=false;
		notify_down=was_online&&
			(type==QRTR_TYPE_BYE||type==QRTR_TYPE_EXIT);
		down_node=node->nid;
	}
	mutex_unlock(&qrtr_lock);
	if(notify_down)qrtr_notify_node_down(down_node);
	if(hello)r=qrtr_hello(node);
	if(announce&&!r)qrtr_announce_local_servers(node,0,0);
	if(lookup)qrtr_announce_local_servers(node,lookup_svc,lookup_inst);
	if(client){
		client->receive(client->priv,&from,p+header,size);
		qrtr_ref_put(&client->ref);
	}
	if(type==QRTR_TYPE_DATA&&confirm){
		qrtr_ctrl_pkt ack={.cmd=htole32(QRTR_TYPE_RESUME_TX),.client={htole32(to.node),htole32(to.port)}};
		int ack_r=qrtr_node_xmit(node,QRTR_TYPE_RESUME_TX,&to,&from,&ack,sizeof(ack),false);
		/* DATA is consumed before its flow-control acknowledgement is sent. */
		if(!r&&!client)r=ack_r;
	}
	qrtr_ref_put(&node->ref);
	return r;
unlock:
	mutex_unlock(&qrtr_lock);
	return r;
}
