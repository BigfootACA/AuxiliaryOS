/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPMh Network-on-Chip provider, derived from Linux mainline.
 */

#define TAG "qcom-icc-rpmh"
#include"icc-rpmh.h"

#define QOS_MAINCTL_LO(qos,port) (0x8U+(qos)->port_offsets[(port)])
#define QOS_URGENCY BIT(3)
#define QOS_PRIORITY (7U<<4)
#define QOS_DISABLE BIT(24)

typedef struct __attribute__((packed)) bcm_db_wire{
	uint8_t unit[4];
	uint8_t width[2];
	uint8_t vcd;
	uint8_t reserved;
}bcm_db_wire;

mutex qcom_icc_lock=mutex_initiator("qcom-icc");
qcom_icc_provider*qcom_providers;
qcom_icc_request*qcom_requests;

static uint16_t wire_le16(const uint8_t value[2]){
	return (uint16_t)value[0]|((uint16_t)value[1]<<8);
}

static uint32_t wire_le32(const uint8_t value[4]){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8)|
		((uint32_t)value[2]<<16)|((uint32_t)value[3]<<24);
}

static bool qcom_node_has_bcm(qcom_icc_node*node,qcom_icc_bcm*bcm){
	for(size_t i=0;i<node->num_bcms;i++)if(node->bcms[i]==bcm)return true;
	return false;
}

static bool qcom_bcm_has_node(qcom_icc_bcm*bcm,qcom_icc_node*node){
	for(size_t i=0;i<bcm->num_nodes;i++)if(bcm->nodes[i]==node)return true;
	return false;
}

int qcom_bcm_init(qcom_icc_bcm*bcm,bcm_voter*voter){
	const bcm_db_wire*wire;
	const void*data;
	qcom_cmd_db_hw_type type;
	size_t length;
	uint32_t address;
	int r;
	if(unlikely(!bcm||!bcm->name||!*bcm->name||!voter||bcm->num_nodes>QCOM_ICC_MAX_LINKS))return EINVAL;
	if(bcm->initialized){
		if(bcm->users&&bcm->voter!=voter)return EBUSY;
		if(bcm->users==UINT_MAX)return EOVERFLOW;
		bcm->voter=voter;
		bcm->users++;
		return 0;
	}
	if((r=qcom_cmd_db_read_addr(bcm->name,&address))!=0)return r;
	if(!address)return ENODEV;
	if((r=qcom_cmd_db_read_slave_id(bcm->name,&type))!=0)return r;
	if(type!=QCOM_CMD_DB_HW_BCM)return ENODEV;
	if((r=qcom_cmd_db_read_aux_data(bcm->name,&data,&length))!=0)return r;
	if(unlikely(!data||length<sizeof(*wire)))return EINVAL;
	wire=data;
	if(unlikely(!bcm->enable_mask&&(!wire_le32(wire->unit)||!wire_le16(wire->width))))
		return EINVAL;
	for(size_t i=0;i<bcm->num_nodes;i++){
		qcom_icc_node*node=bcm->nodes[i];
		if(unlikely(!node||!node->channels||!node->buswidth||node->num_links>QCOM_ICC_MAX_LINKS))return EINVAL;
		if(!qcom_node_has_bcm(node,bcm)&&node->num_bcms>=QCOM_ICC_MAX_BCM_PER_NODE)return EOVERFLOW;
	}
	bcm->addr=address;
	bcm->aux_data=(bcm_db){
		.unit=wire_le32(wire->unit),
		.width=wire_le16(wire->width),
		.vcd=wire->vcd,
		.reserved=wire->reserved,
	};
	if(!bcm->vote_scale)bcm->vote_scale=1000;
	bcm->voter=voter;
	for(size_t i=0;i<bcm->num_nodes;i++){
		qcom_icc_node*node=bcm->nodes[i];
		if(!qcom_node_has_bcm(node,bcm))node->bcms[node->num_bcms++]=bcm;
	}
	bcm->initialized=true;
	bcm->users=1;
	return 0;
}

void qcom_bcm_put(qcom_icc_bcm*bcm){
	if(bcm&&bcm->users&&!--bcm->users)bcm->voter=NULL;
}

static int qcom_qos_clocks_get(qcom_icc_provider*qp){
	int count,r;
	count=of_count_phandle_with_args(&qp->dev->of,"clocks","#clock-cells");
	if(count==-ENOENT)count=0;
	else if(count<0)return -count;
	if(!count)return qp->desc->qos_requires_clocks?EINVAL:0;
	if((size_t)count>SIZE_MAX/sizeof(*qp->clocks))return EOVERFLOW;
	if(!(qp->clocks=zalloc((size_t)count*sizeof(*qp->clocks))))return ENOMEM;
	for(int i=0;i<count;i++){
		qp->clocks[i]=clk_get_index(qp->dev,(unsigned)i);
		if(!qp->clocks[i]){
			r=errno?:EPROBE_DEFER;
			for(int j=0;j<i;j++)clk_put(qp->clocks[j]);
			free(qp->clocks);
			qp->clocks=NULL;
			return r;
		}
	}
	qp->num_clocks=(size_t)count;
	return 0;
}

void qcom_qos_release(qcom_icc_provider*qp){
	if(!qp)return;
	for(size_t i=0;i<qp->num_clocks;i++)clk_put(qp->clocks[i]);
	free(qp->clocks);
	qp->clocks=NULL;
	qp->num_clocks=0;
	if(qp->regmap&&qp->regmap_owned)(void)regmap_exit(qp->regmap);
	qp->regmap=NULL;
	qp->regmap_owned=false;
}

int qcom_qos_configure(qcom_icc_provider*qp){
	bool has_qos=false;
	size_t enabled=0;
	int r=0;
	if(!qp->desc->config)return 0;
	for(size_t i=0;i<qp->desc->num_nodes;i++)if(qp->desc->nodes[i]&&qp->desc->nodes[i]->qosbox){
		has_qos=true;
		break;
	}
	if(!has_qos)return 0;
	if(qp->dev->parent)qp->regmap=regmap_lookup_by_device(qp->dev->parent);
	if(!qp->regmap&&qp->dev->res&&qp->dev->res->length&&qp->dev->res->length<=SIZE_MAX){
		qp->regmap=regmap_init_mmio(
			qp->dev,(void*)(uintptr_t)qp->dev->res->base,(size_t)qp->dev->res->length,qp->desc->config
		);
		if(qp->regmap)qp->regmap_owned=true;
	}
	if(!qp->regmap){
		dev_warn(qp->dev,"QoS register map unavailable, skipping static QoS");
		errno=0;
		return 0;
	}
	if((r=qcom_qos_clocks_get(qp))!=0){
		if(qp->desc->qos_requires_clocks)goto done;
		dev_warn(qp->dev,"QoS clocks unavailable, skipping static QoS");
		r=0;
		goto done;
	}
	for(enabled=0;enabled<qp->num_clocks;enabled++)
		if((r=clk_prepare_enable(qp->clocks[enabled]))!=0)goto disable;
	for(size_t i=0;i<qp->desc->num_nodes&&!r;i++){
		qcom_icc_node*node=qp->desc->nodes[i];
		const qcom_icc_qosbox*qos=node?node->qosbox:NULL;
		if(!qos)continue;
		if(unlikely(!qos->num_ports||qos->num_ports>QCOM_ICC_MAX_PORTS||qos->prio>7)){
			r=EINVAL;
			break;
		}
		for(uint32_t port=0;port<qos->num_ports&&!r;port++){
			uint32_t reg=QOS_MAINCTL_LO(qos,port);
			r=regmap_update_bits(qp->regmap,reg,QOS_DISABLE,qos->prio_fwd_disable?QOS_DISABLE:0);
			if(!r)r=regmap_update_bits(qp->regmap,reg,QOS_PRIORITY,qos->prio<<4);
			if(!r)r=regmap_update_bits(qp->regmap,reg,QOS_URGENCY,qos->urg_fwd?QOS_URGENCY:0);
		}
	}
	disable:
	while(enabled)clk_disable_unprepare(qp->clocks[--enabled]);
	done:
	if(r)qcom_qos_release(qp);
	return r;
}

static size_t qcom_node_slots(void){
	size_t total=0;
	for(qcom_icc_provider*qp=qcom_providers;qp;qp=qp->next){
		if(qp->desc->num_nodes>SIZE_MAX-total)return SIZE_MAX;
		total+=qp->desc->num_nodes;
	}
	return total;
}

static int qcom_node_index(qcom_icc_node**nodes,size_t count,qcom_icc_node*node){
	for(size_t i=0;i<count;i++)if(nodes[i]==node)return (int)i;
	return -1;
}

static int qcom_collect_nodes(qcom_icc_node***result,size_t*result_count){
	qcom_icc_node**nodes;
	size_t capacity=qcom_node_slots(),count=0;
	if(unlikely(!result||!result_count||capacity==SIZE_MAX||capacity>INT_MAX))return EOVERFLOW;
	if(capacity&&!(nodes=zalloc(capacity*sizeof(*nodes))))return ENOMEM;
	else if(!capacity)nodes=NULL;
	for(qcom_icc_provider*qp=qcom_providers;qp;qp=qp->next)
		for(size_t i=0;i<qp->desc->num_nodes;i++){
			qcom_icc_node*node=qp->desc->nodes[i];
			if(node&&qcom_node_index(nodes,count,node)<0)nodes[count++]=node;
		}
	*result=nodes;
	*result_count=count;
	return 0;
}

static int qcom_find_route(qcom_icc_node*source,qcom_icc_node*destination,qcom_icc_node***route,size_t*route_count){
	qcom_icc_node**nodes=NULL,**path=NULL;
	bool*seen=NULL;
	bool incomplete=false;
	int*queue=NULL,*previous=NULL;
	size_t count=0,head=0,tail=0,length=0;
	int source_index,destination_index,current,r;
	if(unlikely(!source||!destination||!route||!route_count))return EINVAL;
	if((r=qcom_collect_nodes(&nodes,&count))!=0)return r;
	if(!count){
		r=EPROBE_DEFER;
		goto done;
	}
	source_index=qcom_node_index(nodes,count,source);
	destination_index=qcom_node_index(nodes,count,destination);
	if(source_index<0||destination_index<0){
		r=EPROBE_DEFER;
		goto done;
	}
	seen=zalloc(count*sizeof(*seen));
	queue=zalloc(count*sizeof(*queue));
	previous=malloc(count*sizeof(*previous));
	if(!seen||!queue||!previous){
		r=ENOMEM;
		goto done;
	}
	for(size_t i=0;i<count;i++)previous[i]=-1;
	seen[source_index]=true;
	queue[tail++]=source_index;
	while(head<tail&&!seen[destination_index]){
		current=queue[head++];
		if(unlikely(nodes[current]->num_links>QCOM_ICC_MAX_LINKS)){
			r=EOVERFLOW;
			goto done;
		}
		for(size_t i=0;i<nodes[current]->num_links;i++){
			int next=qcom_node_index(nodes,count,nodes[current]->link_nodes[i]);
			if(next<0){
				incomplete=true;
				continue;
			}
			if(seen[next])continue;
			seen[next]=true;
			previous[next]=current;
			queue[tail++]=next;
		}
	}
	if(!seen[destination_index]){
		r=incomplete?EPROBE_DEFER:ENODEV;
		goto done;
	}
	for(current=destination_index;current>=0;current=previous[current])length++;
	path=zalloc(length*sizeof(*path));
	if(!path){
		r=ENOMEM;
		goto done;
	}
	current=destination_index;
	for(size_t i=length;i;i--){
		path[i-1]=nodes[current];
		current=previous[current];
	}
	*route=path;
	*route_count=length;
	path=NULL;
	r=0;
	done:
	free(path);
	free(previous);
	free(queue);
	free(seen);
	free(nodes);
	return r;
}

static qcom_icc_request*qcom_request_find(const icc_path*cookie,qcom_icc_request***link){
	qcom_icc_request**at;
	for(at=&qcom_requests;*at&&(*at)->cookie!=cookie;at=&(*at)->next);
	if(link)*link=at;
	return *at;
}

bool qcom_icc_tag_valid(uint32_t tag){
	return !(tag&~(QCOM_ICC_TAG_ALWAYS|QCOM_ICC_TAG_PERF_MODE));
}

void qcom_aggregate(qcom_icc_provider*providers,qcom_icc_request*requests){
	for(qcom_icc_provider*qp=providers;qp;qp=qp->next)
		for(size_t i=0;i<qp->desc->num_nodes;i++){
			qcom_icc_node*node=qp->desc->nodes[i];
			if(node){
				memzero(node->sum_avg,sizeof(node->sum_avg));
				memzero(node->max_peak,sizeof(node->max_peak));
				memzero(node->perf_mode,sizeof(node->perf_mode));
				/* Firmware may still be using the path, e.g. a boot display. */
				if(node->boot_hold)
					for(unsigned bucket=0;bucket<QCOM_ICC_NUM_BUCKETS;bucket++)
						node->sum_avg[bucket]=node->max_peak[bucket]=QCOM_ICC_BOOT_BW;
			}
		}
	for(qcom_icc_request*request=requests;request;request=request->next)
		for(size_t i=0;i<request->num_nodes;i++){
			qcom_icc_node*node=request->nodes[i];
			for(unsigned bucket=0;bucket<QCOM_ICC_NUM_BUCKETS;bucket++){
				if(!(request->tag&BIT(bucket)))continue;
				if(UINT64_MAX-node->sum_avg[bucket]<request->average)
					node->sum_avg[bucket]=UINT64_MAX;
				else node->sum_avg[bucket]+=request->average;
				if(request->peak>node->max_peak[bucket])
					node->max_peak[bucket]=request->peak;
				if((request->tag&QCOM_ICC_TAG_PERF_MODE)&&(request->average||request->peak))
					node->perf_mode[bucket]=true;
			}
		}
}

void qcom_aggregate_all(void){
	qcom_aggregate(qcom_providers,qcom_requests);
}

static int qcom_bcm_add(qcom_icc_bcm**bcms,size_t*count,size_t capacity,qcom_icc_bcm*bcm,bool dirty){
	if(!bcm||!bcm->initialized)return 0;
	if(dirty)bcm->dirty=true;
	for(size_t i=0;i<*count;i++)if(bcms[i]==bcm)return 0;
	if(*count>=capacity)return EOVERFLOW;
	bcms[(*count)++]=bcm;
	return 0;
}

int qcom_icc_bcm_acquire(qcom_icc_provider*qp,size_t index){
	qcom_icc_bcm*bcm;
	bcm_voter*voter;
	const char*name;
	int r;
	if(!qp||!qp->desc||index>=qp->desc->num_bcms||index>=QCOM_ICC_MAX_BCMS)return EINVAL;
	if(qp->bcm_acquired[index]||!(bcm=qp->desc->bcms[index]))return 0;
	if(bcm->voter_idx>=qp->num_voters)return EINVAL;
	voter=qp->voters[bcm->voter_idx];
	name=qp->desc->num_voters?qp->desc->voters[bcm->voter_idx]:NULL;
	if(!voter){
		voter=qcom_icc_bcm_voter_get_active(qp->dev,name);
		if(!voter)return errno?:EPROBE_DEFER;
		qp->voters[bcm->voter_idx]=voter;
		if(!bcm->voter_idx)qp->voter=voter;
	}
	if((r=qcom_bcm_init(bcm,voter))!=0)return r;
	qp->bcm_acquired[index]=true;
	return 0;
}

void qcom_icc_bcms_put(qcom_icc_provider*qp){
	for(size_t i=0;i<qp->desc->num_bcms;i++)if(qp->bcm_acquired[i]){
		qcom_bcm_put(qp->desc->bcms[i]);
		qp->bcm_acquired[i]=false;
	}
}

static int qcom_collect_bcms(
	qcom_icc_node*const*first,size_t first_count,
	qcom_icc_node*const*second,size_t second_count,
	qcom_icc_bcm***result,size_t*result_count
){
	qcom_icc_bcm**bcms;
	size_t capacity=0,count=0;
	int r;
	for(qcom_icc_provider*qp=qcom_providers;qp;qp=qp->next){
		if(qp->desc->num_bcms>SIZE_MAX-capacity)return EOVERFLOW;
		capacity+=qp->desc->num_bcms;
	}
	if(first_count+second_count>(SIZE_MAX-capacity)/QCOM_ICC_MAX_BCM_PER_NODE)
		return EOVERFLOW;
	capacity+=(first_count+second_count)*QCOM_ICC_MAX_BCM_PER_NODE;
	bcms=capacity?zalloc(capacity*sizeof(*bcms)):NULL;
	if(capacity&&!bcms)return ENOMEM;
	for(unsigned pass=0;pass<2;pass++){
		qcom_icc_node*const*nodes=pass?second:first;
		size_t nodes_count=pass?second_count:first_count;
		for(size_t i=0;i<nodes_count;i++)
			for(qcom_icc_provider*qp=qcom_providers;qp;qp=qp->next)
				for(size_t j=0;j<qp->desc->num_bcms;j++){
					qcom_icc_bcm*bcm=qp->desc->bcms[j];
					if(!bcm)continue;
					if(!qcom_bcm_has_node(bcm,nodes[i]))continue;
					if((r=qcom_icc_bcm_acquire(qp,j))!=0)goto fail;
					r=qcom_bcm_add(bcms,&count,capacity,bcm,true);
					if(r)goto fail;
				}
	}
	for(qcom_icc_provider*qp=qcom_providers;qp;qp=qp->next)
		for(size_t i=0;i<qp->desc->num_bcms;i++)if(qp->desc->bcms[i]&&qp->desc->bcms[i]->dirty){
			r=qcom_bcm_add(bcms,&count,capacity,qp->desc->bcms[i],false);
			if(r)goto fail;
		}
	*result=bcms;
	*result_count=count;
	return 0;
	fail:
	free(bcms);
	return r;
}

int qcom_commit_bcms(qcom_icc_bcm**bcms,size_t count){
	bcm_voter*done[QCOM_ICC_MAX_BCMS];
	size_t done_count=0;
	int r;
	for(size_t i=0;i<count;i++){
		bcm_voter*voter=bcms[i]?bcms[i]->voter:NULL;
		bool duplicate=false;
		if(!voter)continue;
		for(size_t j=0;j<done_count;j++)if(done[j]==voter){
			duplicate=true;
			break;
		}
		if(duplicate)continue;
		if(done_count>=ARRAY_SIZE(done))return EOVERFLOW;
		done[done_count++]=voter;
		if((r=qcom_icc_bcm_voter_commit(voter,bcms,count))!=0)return r;
	}
	return 0;
}

int qcom_provider_set(
	icc_provider*provider,const icc_path*cookie,
	const icc_endpoint*source,const icc_endpoint*destination,
	uint32_t average,uint32_t peak,bool releasing
){
	qcom_icc_provider*qp=provider?provider->data:NULL;
	qcom_icc_request*request,*created=NULL,**link=NULL;
	qcom_icc_bcm**bcms=NULL;
	qcom_icc_node**new_route=NULL;
	bool*old_hold=NULL;
	size_t new_count=0,bcm_count=0;
	uint32_t old_average=0,old_peak=0,old_tag=0,tag;
	int r,rollback;
	if(unlikely(!qp||!cookie||!source||!destination||!source->node||!destination->node||source->provider!=provider))return EINVAL;
	if(source->tag&&destination->tag&&source->tag!=destination->tag)return EINVAL;
	tag=source->tag?source->tag:destination->tag;
	if(!tag)tag=QCOM_ICC_TAG_ALWAYS;
	if(!qcom_icc_tag_valid(tag))return EINVAL;
	if((r=mutex_lock(&qcom_icc_lock))!=0)return r;
	if(unlikely(!qp->registered)){
		r=ENODEV;
		goto done;
	}
	request=qcom_request_find(cookie,&link);
	if(!request&&!average&&!peak){
		r=0;
		goto done;
	}
	if(!request){
		r=qcom_find_route(source->node,destination->node,&new_route,&new_count);
		if(r)goto done;
		created=zalloc(sizeof(*created));
		if(!created){
			r=ENOMEM;
			goto done;
		}
		created->cookie=cookie;
		created->nodes=new_route;
		created->num_nodes=new_count;
		new_route=NULL;
		request=created;
	}else{
		old_average=request->average;
		old_peak=request->peak;
		old_tag=request->tag;
	}
	r=qcom_collect_bcms(request->nodes,request->num_nodes,NULL,0,&bcms,&bcm_count);
	if(r)goto done;
	if(average||peak){
		if(!(old_hold=malloc(request->num_nodes*sizeof(*old_hold)))){r=ENOMEM;goto done;}
		for(size_t i=0;i<request->num_nodes;i++)old_hold[i]=request->nodes[i]->boot_hold;
	}
	if(created){
		created->next=qcom_requests;
		qcom_requests=created;
		link=&qcom_requests;
	}
	request->average=average;
	request->peak=peak;
	request->tag=tag;
	if(average||peak)
		for(size_t i=0;i<request->num_nodes;i++)request->nodes[i]->boot_hold=false;
	if(!average&&!peak){
		if(!link)request=qcom_request_find(cookie,&link);
		if(link&&*link==request)*link=request->next;
	}
	qcom_aggregate_all();
	r=qcom_commit_bcms(bcms,bcm_count);
	if(r&&!releasing){
		if(!average&&!peak){
			request->next=*link;
			*link=request;
		}
		if(created){
			qcom_icc_request**created_link;
			(void)qcom_request_find(cookie,&created_link);
			if(*created_link==created)*created_link=created->next;
		}else{
			request->average=old_average;
			request->peak=old_peak;
			request->tag=old_tag;
		}
		if(old_hold)for(size_t i=0;i<request->num_nodes;i++)request->nodes[i]->boot_hold=old_hold[i];
		qcom_aggregate_all();
		for(size_t i=0;i<bcm_count;i++)bcms[i]->dirty=true;
		rollback=qcom_commit_bcms(bcms,bcm_count);
		if(rollback)dev_warn(qp->dev,"failed to restore interconnect vote: %s",strerror(rollback));
		goto done;
	}
	if(!average&&!peak){
		free(request->nodes);
		free(request);
		request=NULL;
	}else if(created)created=NULL;
	done:
	free(old_hold);
	free(bcms);
	free(new_route);
	if(created){
		free(created->nodes);
		free(created);
	}
	mutex_unlock(&qcom_icc_lock);
	return r;
}
