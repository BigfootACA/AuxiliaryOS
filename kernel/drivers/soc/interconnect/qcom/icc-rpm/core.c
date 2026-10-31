/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-icc-rpm"
#include"qcom-icc-rpm.h"

#define RPM_REQUEST_SIZE 12U

static void rpm_put32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)value;
	p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16);
	p[3]=(uint8_t)(value>>24);
}

static int rpm_write(qcom_icc_rpm_data*data,unsigned state,uint32_t type,
	uint32_t id,uint32_t key,uint32_t value){
	uint8_t request[RPM_REQUEST_SIZE];
	rpm_put32(request,key);
	rpm_put32(request+4,sizeof(uint32_t));
	rpm_put32(request+8,value);
	return qcom_rpm_smd_write(data->rpm,(int)state,type,id,request,sizeof(request));
}

static int rpm_set_node(qcom_icc_rpm_data*data,const qcom_icc_rpm_node*node,
	const uint64_t bw[QCOM_ICC_RPM_STATES]){
	int r;
	for(unsigned ctx=0;ctx<QCOM_ICC_RPM_STATES;ctx++){
		uint64_t bps=bw[ctx];
		uint32_t value;
		if(bps>UINT32_MAX/1000ULL)bps=UINT32_MAX/1000ULL;
		value=(uint32_t)(bps*1000ULL);
		if(node->mas_rpm_id>=0&&
		   (r=rpm_write(data,ctx,QCOM_ICC_RPM_BUS_MASTER_REQ,
			(uint32_t)node->mas_rpm_id,QCOM_ICC_RPM_KEY_BW,value)))return r;
		if(node->slv_rpm_id>=0&&
		   (r=rpm_write(data,ctx,QCOM_ICC_RPM_BUS_SLAVE_REQ,
			(uint32_t)node->slv_rpm_id,QCOM_ICC_RPM_KEY_BW,value)))return r;
	}
	return 0;
}

static int rpm_set_bus(qcom_icc_rpm_data*data,uint32_t rate,unsigned ctx,
	bool force){
	const qcom_icc_rpm_clk*clk=data->desc->bus_clk;
	uint32_t value=clk->branch?!!rate:rate;
	if(!force&&rate==data->bus_clk_rate[ctx])return 0;
	int r=rpm_write(data,ctx,clk->resource_type,clk->clock_id,
		QCOM_ICC_RPM_KEY_RATE,value);
	if(!r)data->bus_clk_rate[ctx]=rate;
	return r;
}

static int node_index(const qcom_icc_rpm_data*data,const qcom_icc_rpm_node*node){
	if(!data||!node)return -1;
	for(unsigned i=0;i<data->num_nodes;i++)
		if(data->desc->nodes[i]==node)return (int)i;
	return -1;
}

static int node_index_id(const qcom_icc_rpm_data*data,uint16_t id){
	for(unsigned i=0;i<data->num_nodes;i++){
		const qcom_icc_rpm_node*node=data->desc->nodes[i];
		if(node&&node->id==id)return (int)i;
	}
	return -1;
}

int qcom_icc_rpm_route(const qcom_icc_rpm_data*data,
	const qcom_icc_rpm_node*source,const qcom_icc_rpm_node*destination,
	const qcom_icc_rpm_node***route,size_t*count){
	const qcom_icc_rpm_node**path=NULL;
	int*queue=NULL,*previous=NULL;
	bool*seen=NULL;
	size_t length=0,head=0,tail=0;
	int from,to,r=ENODEV;
	if(unlikely(!data||!source||!destination||!route||!count))return EINVAL;
	if((from=node_index(data,source))<0||(to=node_index(data,destination))<0)return ENODEV;
	seen=zalloc(data->num_nodes*sizeof(*seen));
	queue=zalloc(data->num_nodes*sizeof(*queue));
	previous=malloc(data->num_nodes*sizeof(*previous));
	if(!seen||!queue||!previous){r=ENOMEM;goto done;}
	for(unsigned i=0;i<data->num_nodes;i++)previous[i]=-1;
	seen[from]=true;
	queue[tail++]=(int)from;
	while(head<tail&&!seen[to]){
		const qcom_icc_rpm_node*node=data->desc->nodes[queue[head++]];
		if(!node||node->num_links>QCOM_ICC_RPM_MAX_LINKS){r=EINVAL;goto done;}
		for(unsigned i=0;i<node->num_links;i++){
			int next=node_index_id(data,node->links[i]);
			if(next<0)continue;
			if(seen[next])continue;
			seen[next]=true;
			previous[next]=(int)queue[head-1];
			queue[tail++]=next;
		}
	}
	if(!seen[to])goto done;
	for(int at=to;at>=0;at=previous[at])length++;
	path=zalloc(length*sizeof(*path));
	if(!path){r=ENOMEM;goto done;}
	for(int at=to;at>=0;at=previous[at])path[--length]=data->desc->nodes[at];
	*route=path;
	*count=0;
	for(int at=to;at>=0;at=previous[at])(*count)++;
	path=NULL;
	r=0;
done:
	free(path);
	free(previous);
	free(queue);
	free(seen);
	return r;
}

static int request_find(qcom_icc_rpm_data*data,const icc_path*cookie,
	qcom_icc_rpm_request***link){
	qcom_icc_rpm_request**at;
	for(at=&data->requests;*at;at=&(*at)->next)
		if((*at)->cookie==cookie){
			if(link)*link=at;
			return *at?0:ENOENT;
		}
	return ENOENT;
}

static void aggregate(qcom_icc_rpm_data*data){
	memset(data->state,0,data->num_nodes*sizeof(*data->state));
	for(qcom_icc_rpm_request*request=data->requests;request;request=request->next){
		if(!request->average&&!request->peak)continue;
		for(size_t i=0;i<request->num_nodes;i++){
			int index=node_index(data,request->nodes[i]);
			if(index<0)continue;
			qcom_icc_rpm_state*state=&data->state[index];
			for(unsigned ctx=0;ctx<QCOM_ICC_RPM_STATES;ctx++)
				if(request->tag&BIT(ctx)){
					state->sum_avg[ctx]+=request->average;
					if(request->peak>state->max_peak[ctx])
						state->max_peak[ctx]=request->peak;
				}
		}
	}
}

static uint64_t node_rate(const qcom_icc_rpm_data*data,
	const qcom_icc_rpm_node*node,const qcom_icc_rpm_state*state,unsigned ctx){
	uint64_t average,peak;
	if(!node->buswidth)return 0;
	average=node->channels?state->sum_avg[ctx]/node->channels:state->sum_avg[ctx];
	if(node->ab_coeff||data->desc->ab_coeff){
		uint32_t coeff=node->ab_coeff?node->ab_coeff:data->desc->ab_coeff;
		average=average*coeff/100U;
	}
	if(node->ib_coeff)peak=state->max_peak[ctx]*100U/node->ib_coeff;
	else peak=state->max_peak[ctx];
	if(peak>average)average=peak;
	return average/node->buswidth;
}

static int commit(qcom_icc_rpm_data*data,const qcom_icc_rpm_node*const*nodes,
	size_t count,bool force){
	uint64_t rate[QCOM_ICC_RPM_STATES]={0,0};
	int r;
	for(size_t route=0;route<count;route++){
		int index=node_index(data,nodes[route]);
		if(index<0)return EINVAL;
		if((r=rpm_set_node(data,nodes[route],data->state[index].sum_avg)))return r;
	}
	for(unsigned i=0;i<data->num_nodes;i++){
		const qcom_icc_rpm_node*node=data->desc->nodes[i];
		if(!node)continue;
		for(unsigned ctx=0;ctx<QCOM_ICC_RPM_STATES;ctx++){
			uint64_t value=node_rate(data,node,&data->state[i],ctx);
			if(value>rate[ctx])rate[ctx]=value;
		}
	}
	if(!data->desc->bus_clk)return 0;
	if(data->desc->keep_alive&&rate[QCOM_ICC_RPM_ACTIVE_STATE]<QCOM_ICC_RPM_MIN_BUS_RATE)
		rate[QCOM_ICC_RPM_ACTIVE_STATE]=QCOM_ICC_RPM_MIN_BUS_RATE;
	for(unsigned ctx=0;ctx<QCOM_ICC_RPM_STATES;ctx++)
		if(rate[ctx]>INT_MAX)rate[ctx]=INT_MAX;
	if((r=rpm_set_bus(data,(uint32_t)rate[QCOM_ICC_RPM_ACTIVE_STATE],0,
		force)))return r;
	return rpm_set_bus(data,(uint32_t)rate[QCOM_ICC_RPM_SLEEP_STATE],1,force);
}

int qcom_icc_rpm_set(icc_provider*provider,const icc_path*cookie,
	const icc_endpoint*source,const icc_endpoint*destination,
	uint32_t average,uint32_t peak,bool releasing){
	qcom_icc_rpm_data*data=provider?provider->data:NULL;
	qcom_icc_rpm_request*request=NULL,**link=NULL;
	const qcom_icc_rpm_node**route=NULL;
	qcom_icc_rpm_node*source_node,*destination_node;
	size_t count=0;
	uint32_t old_average=0,old_peak=0,old_tag=0,tag;
	bool created=false,released=false;
	int r;
	(void)releasing;
	if(unlikely(!data||!cookie||!source||!destination||
		!source->node||!destination->node))return EINVAL;
	source_node=source->node;
	destination_node=destination->node;
	tag=source->tag?source->tag:destination->tag;
	if(!tag)tag=QCOM_ICC_RPM_ALWAYS_TAG;
	if(tag&~(QCOM_ICC_RPM_ALWAYS_TAG))return EINVAL;
	if((r=mutex_lock(&data->lock)))return r;
	if(!data->registered){r=ENODEV;goto done;}
	if(request_find(data,cookie,&link)==0)request=*link;
	if(!request&&!average&&!peak){r=0;goto done;}
	if(!request){
		if((r=qcom_icc_rpm_route(data,source_node,destination_node,&route,&count)))goto done;
		if(!(request=zalloc(sizeof(*request)))){r=ENOMEM;goto done;}
		request->cookie=cookie;
		request->nodes=route;
		request->num_nodes=count;
		route=NULL;
		request->next=data->requests;
		data->requests=request;
		link=&data->requests;
		created=true;
	}else{
		old_average=request->average;
		old_peak=request->peak;
		old_tag=request->tag;
	}
	request->average=average;
	request->peak=peak;
	request->tag=tag;
	if(!average&&!peak&&link&&*link==request){
		*link=request->next;
		released=true;
	}
	aggregate(data);
	r=commit(data,request->nodes,request->num_nodes,false);
	if(r){
		int rollback;
		request->average=old_average;
		request->peak=old_peak;
		request->tag=old_tag;
		if(released){
			request->next=*link;
			*link=request;
		}
		if(created)*link=request->next;
		aggregate(data);
		rollback=commit(data,request->nodes,request->num_nodes,true);
		if(rollback)dev_warn(data->dev,"RPM rollback failed: %s",strerror(-rollback));
		if(created){
			free(request->nodes);
			free(request);
			request=NULL;
		}
	}else if(released){
		free(request->nodes);
		free(request);
		request=NULL;
	}
done:
	if(route)free(route);
	mutex_unlock(&data->lock);
	return r;
}

static void request_free(qcom_icc_rpm_data*data){
	qcom_icc_rpm_request*request=data->requests;
	while(request){
		qcom_icc_rpm_request*next=request->next;
		free(request->nodes);
		free(request);
		request=next;
	}
	data->requests=NULL;
}

int qcom_icc_rpm_probe(device*dev){
	qcom_icc_rpm_data*data;
	int r;
	if(unlikely(!dev||!(data=dev->data)||!dev->of.match))return EINVAL;
	if(!(data->desc=dev->of.match->data))return EINVAL;
	memset(data,0,sizeof(*data));
	data->dev=dev;
	data->desc=dev->of.match->data;
	data->num_nodes=data->desc->num_nodes;
	data->state=zalloc(data->num_nodes*sizeof(*data->state));
	if(!data->state)return ENOMEM;
	mutex_init(&data->lock,"qcom-icc-rpm");
	data->rpm=qcom_smd_rpm_get(dev);
	if(!data->rpm){
		r=errno==ENODEV?EPROBE_DEFER:errno?:ENODEV;
		goto fail;
	}
	data->provider=(icc_provider){
		.dev=dev,
		.nodes=(void**)data->desc->nodes,
		.num_nodes=data->num_nodes,
		.xlate=icc_provider_onecell_xlate,
		.set=qcom_icc_rpm_set,
		.data=data,
	};
	if((r=icc_provider_register(&data->provider)))goto fail;
	data->registered=true;
	dev_info(dev,"Qualcomm RPM interconnect provider registered (%u nodes)",
		data->num_nodes);
	return 0;
fail:
	free(data->state);
	data->state=NULL;
	if(data->rpm)qcom_smd_rpm_put(data->rpm);
	data->rpm=NULL;
	return r;
}

int qcom_icc_rpm_remove(device*dev){
	qcom_icc_rpm_data*data=dev?dev->data:NULL;
	int r;
	if(!data||!data->desc)return EINVAL;
	if((r=icc_provider_unregister(&data->provider)))return r;
	data->registered=false;
	request_free(data);
	if(data->rpm)qcom_smd_rpm_put(data->rpm);
	data->rpm=NULL;
	free(data->state);
	data->state=NULL;
	return 0;
}

#include"sdm660-data.h"

const of_match qcom_icc_rpm_of_match[]={
	{"qcom,sdm660-a2noc",&sdm660_a2noc},
	{"qcom,sdm660-bimc",&sdm660_bimc},
	{"qcom,sdm660-cnoc",&sdm660_cnoc},
	{"qcom,sdm660-gnoc",&sdm660_gnoc},
	{"qcom,sdm660-mnoc",&sdm660_mnoc},
	{"qcom,sdm660-snoc",&sdm660_snoc},
	{NULL,NULL},
};

static driver qcom_icc_rpm_driver={
	.id="qcom-icc-rpm",
	.name="Qualcomm RPM interconnect",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_icc_rpm_data),
	.probe=qcom_icc_rpm_probe,
	.remove=qcom_icc_rpm_remove,
	.of=(of_match*)qcom_icc_rpm_of_match,
};

REGISTER_DRIVER(qcom_icc_rpm_driver);
