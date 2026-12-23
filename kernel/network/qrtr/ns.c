/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "qrtr-ns"
#include"qrtr.h"
#include<kernel/core/log.h>

static uint64_t qrtr_server_generation;

void qrtr_ns_remove(qrtr_node*node){
	while(node->servers){
		qrtr_server*server=node->servers;
		node->servers=server->next;
		free(server);
	}
	node->num_servers=0;
}

int qrtr_ns_message(qrtr_node*node,unsigned type,const qrtr_ctrl_pkt*pkt){
	qrtr_server**at,*server;
	qrtr_service service={
		.service=le32toh(pkt->server.service),
		.version=le32toh(pkt->server.instance)&0xff,
		.instance=le32toh(pkt->server.instance)>>8,
		.address={le32toh(pkt->server.node),le32toh(pkt->server.port)},
	};
	if(type==QRTR_TYPE_BYE){
		qrtr_ns_remove(node);
		node->hello=false;
		for(qrtr_flow*f=node->flows;f;f=f->next)f->pending=0,f->retry=false,f->generation++;
		return 0;
	}
	if(type==QRTR_TYPE_DEL_CLIENT){
		uint32_t port=le32toh(pkt->client.port);
		if(le32toh(pkt->client.node)!=node->nid)return EBADMSG;
		for(at=&node->servers;*at;){
			if((*at)->service.address.port!=port){at=&(*at)->next;continue;}
			server=*at;
			*at=server->next;
			free(server);
			node->num_servers--;
		}
		for(qrtr_flow*f=node->flows;f;f=f->next)
			if(f->port==port)f->pending=0,f->retry=false,f->generation++;
		return 0;
	}
	if(type!=QRTR_TYPE_NEW_SERVER&&type!=QRTR_TYPE_DEL_SERVER)return 0;
	if(service.address.node!=node->nid||service.address.port==QRTR_PORT_CTRL||
		!service.service){
		log_debug("drop ns type=%u node=%u svc=%#x ver=%u inst=%u addr=%u:%u",
			type,node->nid,service.service,service.version,service.instance,
			service.address.node,service.address.port);
		return EBADMSG;
	}
	for(at=&node->servers;*at;at=&(*at)->next)
		if((*at)->service.address.port==service.address.port&&
			(*at)->service.service==service.service&&
			(*at)->service.version==service.version&&
			(*at)->service.instance==service.instance)break;
	server=*at;
	if(type==QRTR_TYPE_DEL_SERVER){
		if(server){*at=server->next;free(server);node->num_servers--;}
		return 0;
	}
	if(server&&server->service.service==service.service&&
	   server->service.version==service.version&&server->service.instance==service.instance)
		return 0;
	if(qrtr_server_generation==UINT64_MAX)return ENOSPC;
	if(!server){
		if(node->num_servers>=QRTR_MAX_SERVERS)return ENOSPC;
		if(!(server=zalloc(sizeof(*server))))return ENOMEM;
		*at=server;
		node->num_servers++;
	}
	service.generation=++qrtr_server_generation;
	server->service=service;
	log_debug("new server svc=%#x ver=%u inst=%u addr=%u:%u",
		service.service,service.version,service.instance,
		service.address.node,service.address.port);
	return 0;
}

int qrtr_lookup(uint32_t service,uint32_t version,uint32_t instance,qrtr_service*out,size_t*count){
	size_t found=0,capacity;
	int r;
	if(!count||(!out&&*count))return EINVAL;
	capacity=*count;
	if((r=mutex_lock(&qrtr_lock)))return r;
	for(qrtr_server*s=qrtr_local_servers;s;s=s->next){
		if((service&&s->service.service!=service)||(version&&s->service.version!=version)||
			(instance&&s->service.instance!=instance))continue;
		if(found<capacity)out[found]=s->service;
		found++;
	}
	for(qrtr_node*node=qrtr_nodes;node;node=node->next)
		for(qrtr_server*s=node->servers;s;s=s->next){
			if((service&&s->service.service!=service)||(version&&s->service.version!=version)||
				(instance&&s->service.instance!=instance))continue;
			if(found<capacity)out[found]=s->service;
			found++;
		}
	mutex_unlock(&qrtr_lock);
	*count=found;
	return found>capacity?ENOSPC:0;
}
