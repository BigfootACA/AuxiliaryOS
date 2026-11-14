/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMD edge discovery and RPMsg transport binding. */

#define TAG "qcom-smd"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include"qcom-smd.h"

#define SMD_ALLOC_ENTRY_SIZE 32U
#define SMD_ALLOC_BYTES (QCOM_SMD_ALLOC_TBL_SIZE*SMD_ALLOC_ENTRY_SIZE)

static const struct{
	unsigned alloc_table;
	unsigned info_base;
	unsigned fifo_base;
}smd_smem_items[QCOM_SMD_ALLOC_TBL_COUNT]={
	{13,14,338},
	{266,138,202},
};

static qcom_smd_edge*smd_edges;
static spinlock smd_edges_lock=spinlock_initiator;

static uint32_t smd_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void*smd_default_smem_get(
	void*context,unsigned host,unsigned item,size_t*size
){
	(void)context;
	return qcom_smem_get(host,item,size);
}

int qcom_smd_smem_get(
	qcom_smd_edge*edge,unsigned item,void**pointer,size_t*size
){
	void*value;
	if(unlikely(!edge||!pointer||!size))return EINVAL;
	*pointer=NULL,*size=0;
	value=edge->smem.get(edge->smem.context,edge->remote_pid,item,size);
	if(!value)return errno?:ENOENT;
	*pointer=value;
	return 0;
}

static int smd_default_signal(void*context,qcom_smd_edge*edge){
	(void)context;
	if(edge->mbox_chan)return mbox_send_message(edge->mbox_chan,NULL,0);
	if(edge->ipc_regmap)return regmap_write(
		edge->ipc_regmap,edge->ipc_offset,(uint32_t)BIT(edge->ipc_bit)
	);
	return ENOTCONN;
}

static int smd_edge_signal(qcom_smd_edge*edge){
	return edge->smem.signal(edge->smem.context,edge);
}

int qcom_smd_edge_notify(qcom_smd_edge*edge){
	uintn_t flags;
	if(unlikely(!edge))return EINVAL;
	flags=spinlock_lock_irqsave(&edge->lock);
	if(edge->removing){
		spinlock_unlock_irqrestore(&edge->lock,flags);
		return ENODEV;
	}
	for(qcom_smd_channel*channel=edge->channels;channel;channel=channel->next)
		qcom_smd_channel_irq(channel);
	schedule_work(&edge->work);
	spinlock_unlock_irqrestore(&edge->lock,flags);
	return 0;
}

qcom_smd_channel*qcom_smd_find_channel(
	qcom_smd_edge*edge,const char*name
){
	qcom_smd_channel*channel;
	uintn_t flags;
	if(unlikely(!edge||!name))return NULL;
	flags=spinlock_lock_irqsave(&edge->lock);
	for(channel=edge->channels;channel;channel=channel->next)
		if(strcmp(channel->name,name)==0)break;
	spinlock_unlock_irqrestore(&edge->lock,flags);
	return channel;
}

static int smd_child_channel(
	qcom_smd_edge*edge,const char*name,of_node*out
){
	fdt tree=of_node_get_fdt(&edge->node);
	int child;
	if(!tree)return ENOENT;
	fdt_for_each_subnode(child,tree,edge->node.node){
		const char*channels;
		int length;
		if(!fdt_is_enabled(tree,child))continue;
		channels=fdt_getprop(tree,child,"qcom,smd-channels",&length);
		if(!channels||length<=0||!memchr(channels,0,(size_t)length))continue;
		if(strcmp(channels,name))continue;
		*out=(of_node){.fdt=edge->node.fdt,.node=child};
		return 0;
	}
	return ENOENT;
}

static int smd_rx(
	qcom_smd_channel*channel,const void*data,size_t length,void*private
){
	qcom_smd_device*qsdev;
	qcom_smd_endpoint*endpoint;
	(void)private;
	if(!channel->rpdev)return 0;
	qsdev=container_of(channel->rpdev,qcom_smd_device,rpdev);
	endpoint=qsdev->endpoint;
	if(!endpoint||!endpoint->callback)return 0;
	return endpoint->callback(
		endpoint->ept.rpdev,data,length,endpoint->private,RPMSG_ADDR_ANY
	);
}

int qcom_smd_device_create(qcom_smd_channel*channel){
	qcom_smd_device*qsdev;
	of_node node;
	rpmsg_device*rpdev;
	int r;
	if(unlikely(!channel||!channel->edge))return EINVAL;
	if(channel->rpdev)return EEXIST;
	r=smd_child_channel(channel->edge,channel->name,&node);
	if(r&&r!=ENOENT)return r;
	if(!(qsdev=zalloc(sizeof(*qsdev))))return ENOMEM;
	qsdev->edge=channel->edge,qsdev->channel=channel;
	rpdev=&qsdev->rpdev;
	rpdev->parent=channel->edge->dev;
	if(!r){
		if(!(rpdev->of=malloc(sizeof(*rpdev->of)))){
			free(qsdev);
			return ENOMEM;
		}
		*rpdev->of=node;
	}
	rpdev->ops=&qcom_smd_device_ops;
	rpdev->src=RPMSG_ADDR_ANY,rpdev->dst=RPMSG_ADDR_ANY;
	strlcpy(rpdev->id.name,channel->name,sizeof(rpdev->id.name));
	channel->rpdev=rpdev;
	if((r=rpmsg_device_register(rpdev))!=0){
		channel->rpdev=NULL;
		free(rpdev->of);
		free(qsdev);
		return r;
	}
	return 0;
}

int qcom_smd_device_destroy(qcom_smd_device*device){
	int r;
	if(unlikely(!device))return EINVAL;
	if((r=rpmsg_device_unregister(&device->rpdev))!=0)return r;
	(void)mutex_lock_uninterruptible(&device->channel->rx_lock);
	device->channel->rpdev=NULL;
	mutex_unlock(&device->channel->rx_lock);
	free(device->rpdev.of);
	free(device);
	return 0;
}

static void smd_state_worker(qcom_smd_edge*edge){
	qcom_smd_channel*channel;
	for(channel=edge->channels;channel;channel=channel->next){
		qcom_smd_channel_state remote;
		if(channel->removing)continue;
		qcom_smd_trace(channel,"state worker refresh");
		if(qcom_smd_channel_refresh(channel)){
			dev_warn(edge->dev,"invalid remote state for SMD channel %s",
				channel->name);
			continue;
		}
		remote=qcom_smd_channel_get_state(channel,true);
		if(channel->rpdev&&(remote==QCOM_SMD_CHANNEL_CLOSING||
			remote==QCOM_SMD_CHANNEL_CLOSED||remote==QCOM_SMD_CHANNEL_RESET)){
			int r=qcom_smd_device_destroy(container_of(
				channel->rpdev,qcom_smd_device,rpdev
			));
			if(r)dev_warn(edge->dev,"failed to remove SMD channel %s: %s",
				channel->name,strerror(r));
		}
		if(!channel->rpdev&&(remote==QCOM_SMD_CHANNEL_OPENING||
			remote==QCOM_SMD_CHANNEL_OPENED||
			strcmp(channel->name,"rpm_requests")==0)){
			qcom_smd_trace(channel,"publish RPMsg begin");
			int r=qcom_smd_device_create(channel);
			device_trace_probe_printf(edge->dev,
				"SMD %s: publish RPMsg result %d",channel->name,r);
			if(r&&r!=ENOENT)dev_warn(edge->dev,"failed to publish SMD channel %s: %s",
				channel->name,strerror(r));
		}
		if(channel->rpdev){
			qcom_smd_trace(channel,"receive begin");
			(void)qcom_smd_channel_rx(channel,smd_rx,NULL);
			qcom_smd_trace(channel,"receive end");
		}
	}
}

static void smd_scan_channels(qcom_smd_edge*edge){
	for(unsigned table=0;table<QCOM_SMD_ALLOC_TBL_COUNT;table++){
		uint8_t*alloc;
		size_t size;
		int r=qcom_smd_smem_get(edge,smd_smem_items[table].alloc_table,
			(void**)&alloc,&size);
		if(r||size<SMD_ALLOC_BYTES)continue;
		for(unsigned index=0;index<QCOM_SMD_ALLOC_TBL_SIZE;index++){
			uint8_t*entry=alloc+(size_t)index*SMD_ALLOC_ENTRY_SIZE;
			char name[QCOM_SMD_CHANNEL_NAME_LEN+1]={0};
			size_t info_size=0,fifo_size=0;
			qcom_smd_channel*channel;
			uint32_t cid,flags,refs;
			void*info,*fifo;
			if(edge->allocated[table]&BIT(index))continue;
			if(!entry[0])continue;
			memcpy(name,entry,QCOM_SMD_CHANNEL_NAME_LEN);
			if(!memchr(name,0,sizeof(name)))continue;
			cid=smd_read_le32(entry+20);
			flags=smd_read_le32(entry+24);
			refs=smd_read_le32(entry+28);
			if(!refs||!(flags&QCOM_SMD_FLAGS_PACKET))continue;
			if((flags&QCOM_SMD_FLAGS_EDGE_MASK)!=edge->edge_id)continue;
			if(cid>=QCOM_SMD_ALLOC_TBL_SIZE)continue;
			if(qcom_smd_smem_get(edge,smd_smem_items[table].info_base+cid,&info,&info_size)||
			   qcom_smd_smem_get(edge,smd_smem_items[table].fifo_base+cid,&fifo,&fifo_size))
				continue;
			if(info_size!=2U*sizeof(smd_channel_info_word)&&
			   info_size!=2U*sizeof(smd_channel_info))continue;
			if(fifo_size<2U*(QCOM_SMD_PACKET_HEADER_LEN+2U)||(fifo_size&1U))continue;
			fifo_size/=2U;
			if(fifo_size&(fifo_size-1U))continue;
			device_trace_probe_printf(edge->dev,
				"SMD %s: edge=%u cid=%u info=%zu fifo=%zu create begin",
				name,edge->edge_id,cid,info_size,fifo_size);
			channel=qcom_smd_channel_create(edge,name,info,info_size,
				info_size==2U*sizeof(smd_channel_info_word),fifo,
				(uint8_t*)fifo+fifo_size,fifo_size);
			if(!channel)continue;
			edge->allocated[table]|=BIT(index);
			dev_debug(edge->dev,"found SMD channel %s on edge %u",name,edge->edge_id);
		}
	}
}

static void smd_edge_work(work_struct*work){
	qcom_smd_edge*edge=container_of(work,qcom_smd_edge,work);
	if(__atomic_load_n(&edge->removing,__ATOMIC_ACQUIRE))return;
	smd_scan_channels(edge);
	device_trace_probe(edge->dev,"smd-scan-complete");
	smd_state_worker(edge);
	device_trace_probe(edge->dev,"smd-state-work-complete");
}

static bool smd_edge_irq(unsigned irq,void*private){
	qcom_smd_edge*edge=private;
	(void)irq;
	(void)qcom_smd_edge_notify(edge);
	return true;
}

static void smd_release_signals(qcom_smd_edge*edge){
	if(edge->irq_registered){
		irq_unregister_handler(edge->irq,smd_edge_irq,edge);
		edge->irq_registered=false;
	}
	if(edge->mbox_chan){
		mbox_free_channel(edge->mbox_chan);
		edge->mbox_chan=NULL;
	}
}

static int smd_parse_ipc(qcom_smd_edge*edge){
	of_phandle_args args;
	int r;
	if(!fdt_getprop(of_node_get_fdt(&edge->node),edge->node.node,"qcom,ipc",NULL))return ENOENT;
	if((r=of_parse_phandle_with_fixed_args(&edge->node,"qcom,ipc",2,0,&args))!=0)
		return r;
	if(args.args[1]>=32U)return EINVAL;
	edge->ipc_regmap=syscon_node_to_regmap(&args.node);
	if(!edge->ipc_regmap)return errno?:EPROBE_DEFER;
	edge->ipc_offset=args.args[0],edge->ipc_bit=args.args[1];
	return 0;
}

static int smd_parse_edge(qcom_smd_edge*edge,const qcom_smd_smem_ops*ops){
	char*name;
	unsigned irq;
	irq_type type=IRQ_TYPE_NONE;
	int r,ipc;
	if((r=of_read_u32(&edge->node,"qcom,smd-edge",&edge->edge_id)))return r;
	edge->remote_pid=QCOM_SMEM_HOST_ANY;
	{
		uint32_t pid;
		if(!of_read_u32(&edge->node,"qcom,remote-pid",&pid))
			edge->remote_pid=pid;
	}
	name=of_read_string(&edge->node,"label",NULL);
	if(name){
		strlcpy(edge->name,name,sizeof(edge->name));
		free(name);
	}else if((name=of_get_name(&edge->node,NULL))){
		strlcpy(edge->name,name,sizeof(edge->name));
		free(name);
	}
	if(!edge->name[0])strlcpy(edge->name,"smd",sizeof(edge->name));
	if(ops){
		edge->smem=*ops;
		if(!edge->smem.signal)edge->smem.signal=smd_default_signal;
		edge->signal=smd_edge_signal;
		return 0;
	}
	if(!qcom_smem_is_available())return EPROBE_DEFER;
	edge->smem=(qcom_smd_smem_ops){
		.get=smd_default_smem_get,
		.signal=smd_default_signal,
	};
	edge->signal=smd_edge_signal;
	edge->mbox_client=(mbox_client){
		.dev=edge->dev,
		.name="qcom-smd",
		.tx_tout_ms=1000U,
	};
	if(fdt_getprop(of_node_get_fdt(&edge->node),edge->node.node,"mboxes",NULL)){
		edge->mbox_chan=mbox_request_channel_by_index(
			edge->dev,&edge->mbox_client,0
		);
		if(!edge->mbox_chan)return errno?:EPROBE_DEFER;
	}else if((ipc=smd_parse_ipc(edge))!=0)return ipc;
	if((r=of_irq_get(&edge->node,0,&irq,&type)))return r;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0&&r!=ENOTSUP)return r;
	if((r=irq_register(irq,smd_edge_irq,edge,"qcom-smd")))return r;
	edge->irq=irq,edge->irq_registered=true;
	irq_enable(irq);
	return 0;
}

static qcom_smd_edge*smd_find_edge_locked(of_node*node){
	qcom_smd_edge*edge;
	for(edge=smd_edges;edge;edge=edge->registry_next)
		if(of_node_get_fdt(&edge->node)==of_node_get_fdt(node)&&
		   edge->node.node==node->node)break;
	return edge;
}

qcom_smd_edge*qcom_smd_register_edge_ops(
	device*parent,of_node*node,const qcom_smd_smem_ops*ops
){
	qcom_smd_edge*edge;
	int r;
	if(unlikely(!parent||!node||!node->fdt)){
		SETERR(EINVAL);
		return NULL;
	}
	spinlock_lock(&smd_edges_lock);
	edge=smd_find_edge_locked(node);
	if(edge){
		if(edge->busy||edge->removing){
			spinlock_unlock(&smd_edges_lock);
			SETERR(EBUSY);
			return NULL;
		}
		edge->refs++;
		spinlock_unlock(&smd_edges_lock);
		return edge;
	}
	if(!(edge=zalloc(sizeof(*edge)))){
		spinlock_unlock(&smd_edges_lock);
		SETERR(ENOMEM);
		return NULL;
	}
	edge->dev=parent,edge->node=*node,edge->busy=true,edge->refs=1;
	spinlock_init(&edge->lock);
	INIT_WORK(&edge->work,smd_edge_work);
	edge->registry_next=smd_edges,smd_edges=edge;
	spinlock_unlock(&smd_edges_lock);
	if((r=smd_parse_edge(edge,ops))!=0)goto fail;
	spinlock_lock(&smd_edges_lock);
	edge->busy=false;
	spinlock_unlock(&smd_edges_lock);
	schedule_work(&edge->work);
	return edge;
fail:
	spinlock_lock(&smd_edges_lock);
	for(qcom_smd_edge**at=&smd_edges;*at;at=&(*at)->registry_next)
		if(*at==edge){*at=edge->registry_next;break;}
	spinlock_unlock(&smd_edges_lock);
	smd_release_signals(edge);
	free(edge);
	SETERR(r);
	return NULL;
}

qcom_smd_edge*qcom_smd_register_edge(device*parent,of_node*node){
	return qcom_smd_register_edge_ops(parent,node,NULL);
}

int qcom_smd_unregister_edge(qcom_smd_edge*edge){
	qcom_smd_channel*channel;
	int r=0;
	if(unlikely(!edge))return EINVAL;
	spinlock_lock(&smd_edges_lock);
	if(edge->refs>1){
		edge->refs--;
		spinlock_unlock(&smd_edges_lock);
		return 0;
	}
	if(edge->busy||edge->removing){
		spinlock_unlock(&smd_edges_lock);
		return EBUSY;
	}
	edge->removing=true;
	spinlock_unlock(&smd_edges_lock);
	{
		uintn_t flags=spinlock_lock_irqsave(&edge->lock);
		edge->removing=true;
		spinlock_unlock_irqrestore(&edge->lock,flags);
	}
	if(edge->teardown_hook)edge->teardown_hook(edge);
	if(edge->irq_registered)irq_disable(edge->irq);
	cancel_work_sync(&edge->work);
	for(channel=edge->channels;channel;channel=channel->next){
		if(!channel->rpdev)continue;
		if((r=qcom_smd_device_destroy(container_of(
			channel->rpdev,qcom_smd_device,rpdev
		)))!=0)goto restore;
	}
	while(edge->channels){
		channel=edge->channels;
		if((r=qcom_smd_channel_destroy(channel))!=0)goto restore;
	}
	smd_release_signals(edge);
	spinlock_lock(&smd_edges_lock);
	for(qcom_smd_edge**at=&smd_edges;*at;at=&(*at)->registry_next)
		if(*at==edge){*at=edge->registry_next;break;}
	spinlock_unlock(&smd_edges_lock);
	free(edge);
	return 0;
restore:
	{
		uintn_t flags=spinlock_lock_irqsave(&edge->lock);
		edge->removing=false;
		spinlock_unlock_irqrestore(&edge->lock,flags);
	}
	if(edge->teardown_hook)edge->teardown_hook(edge);
	if(edge->irq_registered)irq_enable(edge->irq);
	spinlock_lock(&smd_edges_lock);
	edge->removing=false;
	spinlock_unlock(&smd_edges_lock);
	return r;
}

typedef struct smd_driver_edges{
	qcom_smd_edge**edges;
	unsigned count;
}smd_driver_edges;

static int smd_acquire_edge(smd_driver_edges*state,device*parent,of_node*node){
	qcom_smd_edge**edges;
	qcom_smd_edge*edge;
	if(!(edges=realloc(state->edges,sizeof(*edges)*(state->count+1U))))return ENOMEM;
	state->edges=edges;
	if(!(edge=qcom_smd_register_edge(parent,node)))return errno?:ENODEV;
	state->edges[state->count++]=edge;
	return 0;
}

static int smd_release_edges(smd_driver_edges*state){
	unsigned count=state->count,retained=0;
	int first=0,r;
	for(unsigned index=count;index>0;index--){
		qcom_smd_edge*edge=state->edges[index-1U];
		if(!edge)continue;
		if((r=qcom_smd_unregister_edge(edge))!=0){
			if(!first)first=r;
			continue;
		}
		state->edges[index-1U]=NULL;
		state->count--;
	}
	for(unsigned index=0;index<count;index++)
		if(state->edges[index])state->edges[retained++]=state->edges[index];
	for(unsigned index=retained;index<count;index++)state->edges[index]=NULL;
	state->count=retained;
	if(!retained)free(state->edges),state->edges=NULL;
	return first;
}

static int smd_probe_failed(device*dev,smd_driver_edges*state,int error){
	int cleanup=smd_release_edges(state);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:error;
}

static int qcom_smd_probe(device*dev){
	smd_driver_edges*state=dev?dev->data:NULL;
	fdt tree;
	int child,r;
	if(unlikely(!dev||!state||!(tree=of_node_get_fdt(&dev->of))))return EINVAL;
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={.fdt=dev->of.fdt,.node=child};
		if(!fdt_is_enabled(tree,child)||!fdt_getprop(tree,child,"qcom,smd-edge",NULL))continue;
		if((r=smd_acquire_edge(state,dev,&node))!=0)return smd_probe_failed(dev,state,r);
	}
	return 0;
}

static int qcom_smd_remove(device*dev){
	return dev&&dev->data?smd_release_edges(dev->data):EINVAL;
}

static int qcom_smd_edge_probe(device*dev){
	smd_driver_edges*state=dev?dev->data:NULL;
	int result;
	if(unlikely(!dev||!state))return EINVAL;
	result=smd_acquire_edge(state,dev,&dev->of);
	return result?smd_probe_failed(dev,state,result):0;
}

static int qcom_rpm_proc_probe(device*dev){
	smd_driver_edges*state=dev?dev->data:NULL;
	of_node node;
	fdt tree;
	int child,result;
	if(unlikely(!dev||!state||!(tree=of_node_get_fdt(&dev->of))))return EINVAL;
	child=of_subnode_offset(tree,dev->of.node,"smd-edge");
	if(child==-FDT_ERR_NOTFOUND)return 0;
	if(child<0||!fdt_is_enabled(tree,child))return child<0?EINVAL:0;
	node=(of_node){.fdt=dev->of.fdt,.node=child};
	result=smd_acquire_edge(state,dev,&node);
	return result?smd_probe_failed(dev,state,result):0;
}

static const of_match qcom_smd_matches[]={
	{"qcom,smd",NULL},{NULL,NULL},
};

static const of_match qcom_smd_edge_matches[]={
	{"qcom,smd-edge",NULL},{NULL,NULL},
};

static const of_match qcom_rpm_proc_matches[]={
	{"qcom,rpm-proc",NULL},{NULL,NULL},
};

static driver qcom_smd_driver={
	.id="qcom-smd",
	.name="Qualcomm Shared Memory Driver",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(smd_driver_edges),
	.probe=qcom_smd_probe,
	.remove=qcom_smd_remove,
	.of=(of_match*)qcom_smd_matches,
	.features={.irq=true},
};

static driver qcom_smd_edge_driver={
	.id="qcom-smd-edge",
	.name="Qualcomm SMD Edge",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(smd_driver_edges),
	.probe=qcom_smd_edge_probe,
	.remove=qcom_smd_remove,
	.of=(of_match*)qcom_smd_edge_matches,
	.features={.irq=true},
};

static driver qcom_rpm_proc_driver={
	.id="qcom-rpm-proc",
	.name="Qualcomm RPM Processor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(smd_driver_edges),
	.probe=qcom_rpm_proc_probe,
	.remove=qcom_smd_remove,
	.of=(of_match*)qcom_rpm_proc_matches,
	.features={.irq=true},
};

REGISTER_DRIVER(qcom_smd_driver);
REGISTER_DRIVER(qcom_smd_edge_driver);
REGISTER_DRIVER(qcom_rpm_proc_driver);
