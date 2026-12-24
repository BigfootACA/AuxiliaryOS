/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah"
#include"gunyah-private.h"
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<kernel/core/irq-thread.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/mm/memory.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<platform.h>

typedef struct gh_device{
	gh_hyp hyp;
	gh_ident ident;
	gh_abi abi;
	gh_hyp_status tx_status,rx_status;
	bool attempted;
	/* a hypervisor node whose resource-manager child is the instance */
	bool container;
	int probe_result;
	uint64_t tx;
	uint64_t rx;
	gh_rm_io io;
	gh_rm_endpoint endpoint;
	of_node endpoint_node;
	gh_rm rm;
	gh_rm_vm diagnostic_vm;
	gh_host host;
	of_node node;
	of_node bound_node;
	of_node reported_peer;
	/* the refusal probe_check last logged as an error, NULL since it passed */
	const char*refused;
	int refused_error;
	uint64_t refused_detail;
	irq_thread*rx_thread;
	mbox_chan*mailbox_tx;
	mbox_chan*mailbox_rx;
	mbox_client mailbox_tx_client;
	mbox_client mailbox_rx_client;
	gh_rm_mailbox_queue mailbox_queue;
}gh_device;

static gh_device*primary;
static gh_host*test_host;
static mutex primary_lock=mutex_initiator("gunyah-primary");
static int remove_device(device*dev);

static bool gh_rm_dt_is_resource_manager(fdt tree,int node){
	return !fdt_node_check_compatible(tree,node,"gunyah-resource-manager")||
		!fdt_node_check_compatible(tree,node,"qcom,resource-manager-1-0")||
		!fdt_node_check_compatible(tree,node,"qcom,resource-manager");
}

static bool gh_rm_dt_is_hypervisor(fdt tree,int node){
	return !fdt_node_check_compatible(tree,node,"gunyah-hypervisor")||
		!fdt_node_check_compatible(tree,node,"qcom,gunyah-hypervisor")||
		!fdt_node_check_compatible(tree,node,"qcom,haven-hypervisor");
}

static bool gh_rm_dt_has_child(fdt tree,int parent){
	for(int node=fdt_first_subnode(tree,parent);node>=0;node=fdt_next_subnode(tree,node))
		if(fdt_is_enabled(tree,node)&&gh_rm_dt_is_resource_manager(tree,node))return true;
	return false;
}

void gh_rm_mailbox_queue_init(gh_rm_mailbox_queue*queue){
	if(!queue)return;
	*queue=(gh_rm_mailbox_queue){0};
	spinlock_init(&queue->lock);
}

int gh_rm_mailbox_queue_push(gh_rm_mailbox_queue*queue,const void*packet,size_t length){
	uintn_t flags;
	unsigned slot;
	if(!queue)return EINVAL;
	if(!packet||!length||length>GH_RM_PACKET_SIZE){
		flags=spinlock_lock_irqsave(&queue->lock);
		queue->error=EMSGSIZE;
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EMSGSIZE;
	}
	flags=spinlock_lock_irqsave(&queue->lock);
	if(queue->tail-queue->head>=GH_RM_MAILBOX_QUEUE){
		queue->error=ENOBUFS;
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return ENOBUFS;
	}
	slot=queue->tail++%GH_RM_MAILBOX_QUEUE;
	memcpy(queue->packets[slot],packet,length);
	queue->lengths[slot]=length;
	spinlock_unlock_irqrestore(&queue->lock,flags);
	return 0;
}

int gh_rm_mailbox_queue_pop(gh_rm_mailbox_queue*queue,void*packet,size_t*length,bool*ready){
	uintn_t flags;
	unsigned slot;
	size_t received;
	int error;
	if(!queue||!packet||!length)return EINVAL;
	flags=spinlock_lock_irqsave(&queue->lock);
	error=queue->error;
	if(error){
		queue->error=0;
		if(ready)*ready=false;
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return error;
	}
	if(queue->head==queue->tail){
		if(ready)*ready=false;
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EAGAIN;
	}
	slot=queue->head%GH_RM_MAILBOX_QUEUE;
	received=queue->lengths[slot];
	if(*length<received){
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EMSGSIZE;
	}
	queue->head++;
	memcpy(packet,queue->packets[slot],received);
	*length=received;
	if(ready)*ready=queue->head!=queue->tail;
	spinlock_unlock_irqrestore(&queue->lock,flags);
	return 0;
}

void gh_rm_mailbox_release(mbox_chan**tx,mbox_chan**rx){
	if(!tx||!rx)return;
	if(*tx)mbox_free_channel(*tx);
	if(*rx)mbox_free_channel(*rx);
	*tx=*rx=NULL;
}

int gh_rm_dt_caps(of_node*node,uint64_t*tx,uint64_t*rx){
	if(!node||!tx||!rx)return EINVAL;
	fdt tree=of_node_get_fdt(node);
	if(!tree||fdt_check_header(tree)||!of_is_enabled(node)||!gh_rm_dt_is_resource_manager(tree,node->node))return ENODEV;
	int parent=of_parent_offset(tree,node->node);
	if(parent<0||!fdt_is_enabled(tree,parent))return ENODEV;
	if(fdt_node_check_compatible(tree,parent,"gunyah-hypervisor")&&
		fdt_node_check_compatible(tree,parent,"qcom,gunyah-hypervisor")&&
		fdt_node_check_compatible(tree,parent,"qcom,haven-hypervisor"))return ENODEV;
	if(fdt_address_cells(tree,parent)!=2||fdt_size_cells(tree,parent)!=0)return EINVAL;
	if(of_count_u64(node,"reg")!=2||of_read_u64_index(node,"reg",0,tx)<0||
		of_read_u64_index(node,"reg",1,rx)<0||!*tx||!*rx||*tx==UINT64_MAX||*rx==UINT64_MAX||*tx==*rx)return EINVAL;
	return 0;
}

bool gh_rm_dt_same_irqs(of_node*node,of_node*bound){
	of_node parent,other_parent;
	uint64_t tx,rx;
	uint32_t cells;
	int length,other_length;
	fdt tree=of_node_get_fdt(node);
	const void*irqs,*other;
	if(!tree||tree!=of_node_get_fdt(bound)||node->node==bound->node||
		gh_rm_dt_caps(node,&tx,&rx)||gh_rm_dt_caps(bound,&tx,&rx)||
		of_irq_get_parent(node,&parent)||of_irq_get_parent(bound,&other_parent)||
		parent.node!=other_parent.node||of_read_u32(&parent,"#interrupt-cells",&cells)||
		!cells||cells>OF_MAX_PHANDLE_ARGS)return false;
	irqs=fdt_getprop(tree,node->node,"interrupts",&length);
	other=fdt_getprop(tree,bound->node,"interrupts",&other_length);
	return irqs&&other&&length==(int)(2U*cells*sizeof(fdt32_t))&&
		length==other_length&&!memcmp(irqs,other,(size_t)length);
}

int gh_rm_dt_select(of_node*seed,of_node*selected,int(*validate)(of_node*node,void*data),void*data){
	uint64_t tx,rx;
	if(!selected)return EINVAL;
	*selected=(of_node){0};
	int result=gh_rm_dt_caps(seed,&tx,&rx);
	if(result)return result;
	fdt tree=of_node_get_fdt(seed);
	int node=-1;
	while((node=fdt_next_node(tree,node,NULL))>=0){
		of_node candidate={.fdt=seed->fdt,.node=node};
		if(!gh_rm_dt_is_resource_manager(tree,node))continue;
		if(node==seed->node||gh_rm_dt_same_irqs(&candidate,seed)){
			uint64_t candidate_tx,candidate_rx;
			if(gh_rm_dt_caps(&candidate,&candidate_tx,&candidate_rx))return EPROTO;
			if(selected->fdt&&gh_rm_dt_caps(selected,&tx,&rx)==0&&
				(tx!=candidate_tx||rx!=candidate_rx))return EPROTO;
			*selected=candidate;
		}
	}
	if(node<0&&node!=-FDT_ERR_NOTFOUND)return EPROTO;
	/* Firmware appends its current transport after any input-tree alias. */
	return validate?validate(selected,data):0;
}

bool gh_rm_dt_vmid_reserved(of_node*node,uint16_t vmid){
	fdt tree=of_node_get_fdt(node);
	if(!tree||fdt_check_header(tree))return true;
	int offset=-1;
	while((offset=of_node_offset_by_compatible(tree,offset,"qcom,gh-secure-vm-loader"))>=0){
		of_node peer={.fdt=node->fdt,.node=offset};
		uint32_t id;
		if(of_read_u32(&peer,"qcom,vmid",&id)||id==vmid)return true;
	}
	return offset!=-FDT_ERR_NOTFOUND;
}

/* Every probe pass tries a refused device again, so a refusal is an error only when it changes. */
static bool probe_check_refusal_new(device*dev,const char*what,int error,uint64_t detail){
	gh_device*data=dev->data;
	if(data->refused&&!strcmp(data->refused,what)&&data->refused_error==error&&data->refused_detail==detail){
		dev_dbg(dev,"RM %s still refused: %s",what,strerror(error));
		return false;
	}
	data->refused=what;
	data->refused_error=error;
	data->refused_detail=detail;
	return true;
}

/* A boot description the hypervisor left that this kernel cannot read: say which and why. */
static void probe_check_refuse(device*dev,const char*property,int length,int error){
	char path[128];
	fdt tree=of_node_get_fdt(&dev->of);
	if(!probe_check_refusal_new(dev,property,error,(uint64_t)length))return;
	if(!tree||fdt_get_path(tree,dev->of.node,path,sizeof(path)))strcpy(path,"?");
	dev_err(dev,"%s: unreadable /%s (%d bytes): %s; the resource manager stays unbound",
		path,property,length,strerror(error));
}

/* RM descriptions this kernel will not pick between: list every candidate so the conflict is visible. */
static void probe_check_reject(device*dev,fdt tree,const char*step,int error){
	char where[128];
	uint64_t candidates=0;
	for(int node=-1;(node=fdt_next_node(tree,node,NULL))>=0;){
		of_node candidate={.fdt=&tree,.node=node};
		uint64_t tx,rx;
		if(!gh_rm_dt_caps(&candidate,&tx,&rx))candidates=((candidates*31+(uint64_t)node)*31+tx)*31+rx;
	}
	if(!probe_check_refusal_new(dev,step,error,candidates))return;
	if(fdt_get_path(tree,dev->of.node,where,sizeof(where)))strcpy(where,"?");
	dev_err(dev,"%s: RM %s failed: %s (errno %d); the resource manager stays unbound",
		where,step,strerror(error),error);
	for(int node=-1;(node=fdt_next_node(tree,node,NULL))>=0;){
		of_node candidate={.fdt=&tree,.node=node};
		uint64_t tx,rx;
		char path[128];
		if(gh_rm_dt_caps(&candidate,&tx,&rx))continue;
		if(fdt_get_path(tree,node,path,sizeof(path)))strcpy(path,"?");
		dev_err(dev,"RM candidate %s TX=0x%llx RX=0x%llx",path,(unsigned long long)tx,(unsigned long long)rx);
	}
}

static int probe_check(device*dev){
	gh_device*data=dev?dev->data:NULL;
	if(!data||!dev->of.fdt)return EINVAL;
	fdt tree=of_node_get_fdt(&dev->of);
	bool resource=gh_rm_dt_is_resource_manager(tree,dev->of.node);
	bool hypervisor=gh_rm_dt_is_hypervisor(tree,dev->of.node);
	if(!resource&&!hypervisor)return ENODEV;
	/*
	 * With an RM child the hypervisor node only holds it: it starts empty,
	 * as a bus would, so the device core probes the child. A parent-only
	 * instance is the fallback for firmware with no RM child.
	 */
	data->container=hypervisor&&gh_rm_dt_has_child(tree,dev->of.node);
	if(data->container)return 0;
	gh_rm_endpoint endpoint;
	int discovery=gh_rm_discover_fdt(of_node_get_fdt(&dev->of),&endpoint);
	if(discovery!=0&&discovery!=ENODEV){
		if(discovery!=EPROBE_DEFER)probe_check_reject(dev,tree,"discovery",discovery);
		return discovery;
	}
	if(!discovery)data->endpoint=endpoint;
	int length;
	const void*boot=fdt_getprop(tree,0,"qcom,gunyah-boot-info",&length);
	if(boot){
		gh_rm_boot_info info;
		int parsed=gh_rm_parse_boot_info(boot,(size_t)length,&info);
		if(parsed){
			probe_check_refuse(dev,"qcom,gunyah-boot-info",length,parsed);
			return EPROTO;
		}
	}
	const void*dtbo=fdt_getprop(tree,0,"qcom,gunyah-rm-dtbo",&length);
	if(dtbo){
		gh_rm_endpoint info;
		int parsed=gh_rm_parse_boot_dtbo(dtbo,(size_t)length,&info);
		if(parsed){
			probe_check_refuse(dev,"qcom,gunyah-rm-dtbo",length,parsed);
			return EPROTO;
		}
	}
	of_node selected;
	int result=gh_rm_dt_select(&dev->of,&selected,NULL,NULL);
	if(result){
		if(result!=ENODEV&&result!=EPROBE_DEFER)probe_check_reject(dev,tree,"candidate selection",result);
		return result;
	}
	data->refused=NULL;
	if(selected.node!=dev->of.node){
		if(data->reported_peer.node!=selected.node||of_node_get_fdt(&data->reported_peer)!=of_node_get_fdt(&selected)){
			uint64_t tx,rx;
			gh_rm_dt_caps(&dev->of,&tx,&rx);
			dev_dbg(dev,"RM candidate TX=0x%llx RX=0x%llx",(unsigned long long)tx,(unsigned long long)rx);
			dev_info(dev,"RM candidate superseded by %s; HVC not issued, RM reply unavailable",
				fdt_get_name(of_node_get_fdt(&selected),selected.node,NULL));
			data->reported_peer=selected;
		}
		return ENODEV;
	}
	mutex_lock_uninterruptible(&primary_lock);
	if(primary&&primary->node.fdt!=dev->of.fdt){
		/* A different live tree cannot share the one RM authority. */
		result=ENODEV;
		dev_dbg(dev,"RM candidate belongs to another live tree; skipping");
	}else if(primary&&gh_rm_dt_same_irqs(&dev->of,&primary->node)){
		if(of_node_get_fdt(&data->reported_peer)!=of_node_get_fdt(&primary->node)||
			data->reported_peer.node!=primary->node.node){
			dev_info(dev,"RM endpoint already bound; skipping duplicate candidate %s",dev->id);
			data->reported_peer=primary->node;
		}
		result=ENODEV;
	}
	mutex_unlock(&primary_lock);
	return result;
}

static int send_packet(void*data,const void*packet,size_t length,bool push,gh_rm_io_status*status){
	gh_device*dev=data;
	int result=gh_hyp_send(&dev->hyp,dev->tx,packet,length,push,&dev->tx_status);
	if(status)*status=(gh_rm_io_status){.raw=dev->tx_status.raw,.valid=dev->tx_status.valid,
		.queue_ready=dev->tx_status.queue_ready,
		.not_sent=result&&result!=EPROTO&&dev->tx_status.valid&&dev->tx_status.raw};
	if(result&&result!=EAGAIN)log_info("msgq TX cap=0x%llx HVC valid=%u raw=0x%llx result=%d",
		(unsigned long long)dev->tx,dev->tx_status.valid,(unsigned long long)dev->tx_status.raw,result);
	return result;
}

static void mailbox_receive(mbox_client*client,const void*message,size_t length){
	gh_device*dev=client?client->con_priv:NULL;
	if(!dev||client!=&dev->mailbox_rx_client||!message)return;
	int result=gh_rm_mailbox_queue_push(&dev->mailbox_queue,message,length);
	if(result)log_error("RM mailbox RX queue rejected %zu-byte packet: %s",length,strerror(result));
}

static int mailbox_send_packet(void*data,const void*packet,size_t length,bool push,gh_rm_io_status*status){
	gh_device*dev=data;
	int result;
	(void)push;
	if(!dev||!dev->mailbox_tx)return ENODEV;
	result=mbox_send_message_wait(dev->mailbox_tx,packet,length,1000);
	if(result<0)result=-result;
	if(status)*status=(gh_rm_io_status){.raw=result?result:0,.valid=true,.queue_ready=true};
	return result;
}

static int mailbox_recv_packet(void*data,void*packet,size_t*length,gh_rm_io_status*status){
	gh_device*dev=data;
	bool ready=false;
	if(!dev||!packet||!length)return EINVAL;
	int result=gh_rm_mailbox_queue_pop(&dev->mailbox_queue,packet,length,&ready);
	if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,.queue_ready=ready};
	return result;
}

static device*mailbox_owner(device*fallback,device*selected){
	return selected?:fallback;
}

static device*endpoint_device(device*fallback,const of_node*selected){
	if(!selected||!selected->fdt)return fallback;
	return device_find_by_node(of_node_get_fdt((of_node*)selected),selected->node);
}

static void mailbox_defer_supplier(device*consumer,device*owner,unsigned index){
	of_phandle_args args;
	if(!consumer||!owner||of_parse_phandle_with_args(&owner->of,"mboxes",
		"#mbox-cells",(int)index,&args))return;
	device_defer_supplier(consumer,&args.node,"mailbox");
}

static int mailbox_setup(gh_device*dev,device*fallback,device*selected){
	unsigned count;
	device*owner=mailbox_owner(fallback,selected);
	if(!dev||!owner)return EINVAL;
	count=of_count_phandle_with_args(&owner->of,"mboxes","#mbox-cells");
	if(count!=2)return count<2?ENOTSUP:EINVAL;
	gh_rm_mailbox_queue_init(&dev->mailbox_queue);
	dev->mailbox_tx_client=(mbox_client){.dev=owner,.name="gunyah-rm-tx",
		.tx_tout_ms=1000,.con_priv=dev};
	dev->mailbox_rx_client=(mbox_client){.dev=owner,.name="gunyah-rm-rx",
		.rx_callback=mailbox_receive,.con_priv=dev};
	dev->mailbox_tx=mbox_request_channel_by_index(owner,&dev->mailbox_tx_client,0);
	dev->mailbox_rx=mbox_request_channel_by_index(owner,&dev->mailbox_rx_client,1);
	if(!dev->mailbox_tx||!dev->mailbox_rx){
		if(!dev->mailbox_tx)mailbox_defer_supplier(fallback,owner,0);
		if(!dev->mailbox_rx)mailbox_defer_supplier(fallback,owner,1);
		gh_rm_mailbox_release(&dev->mailbox_tx,&dev->mailbox_rx);
		return EPROBE_DEFER;
	}
	return 0;
}

int gh_rm_probe_test_mailbox_defer(device*consumer,device*selected){
	gh_device*dev=zalloc(sizeof(*dev));
	if(!dev)return ENOMEM;
	int result=mailbox_setup(dev,consumer,selected);
	gh_rm_mailbox_release(&dev->mailbox_tx,&dev->mailbox_rx);
	free(dev);
	return result;
}

int gh_rm_probe_test_selected_device(device*fallback,device*selected,device**owner){
	if(!owner)return EINVAL;
	*owner=mailbox_owner(fallback,selected);
	return *owner?0:EPROBE_DEFER;
}

static int discover_boot_dtbo(fdt tree,gh_rm_endpoint*out){
	int length;
	const void*direct=fdt_getprop(tree,0,"qcom,gunyah-rm-dtbo",&length);
	if(direct){
		int result=gh_rm_parse_boot_dtbo(direct,(size_t)length,out);
		return result;
	}
	const void*boot=fdt_getprop(tree,0,"qcom,gunyah-boot-info",&length);
	if(!boot)return ENODEV;
	gh_rm_boot_info info={0};
	int result=gh_rm_parse_boot_info(boot,(size_t)length,&info);
	if(result)return result;
	gh_rm_endpoint found={0};
	unsigned matches=0;
	for(unsigned i=0;i<info.dtbo_count;i++){
		uintn_t mapping=mm_map_kernel_phy_mem(info.dtbo[i].base,info.dtbo[i].size,
			MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE});
		if(!mapping)return ENOMEM;
		gh_rm_endpoint candidate={0};
		result=fdt_check_full((const void*)mapping,info.dtbo[i].size)?EPROTO:
			gh_rm_parse_boot_dtbo((const void*)mapping,info.dtbo[i].size,&candidate);
		int unmap=mm_unmap_virt(mapping,info.dtbo[i].size);
		if(!result&&unmap)result=unmap;
		if(result==ENODEV)continue;
		if(result)return result;
		if(matches&&!gh_rm_endpoint_equal(&found,&candidate))return EPROTO;
		found=candidate;matches++;
	}
	if(!matches)return ENODEV;
	*out=found;
	return 0;
}


int gh_rm_discover_live_endpoint(of_node*seed,gh_rm_endpoint*out,of_node*node){
	if(!seed)return EINVAL;
	fdt tree=of_node_get_fdt(seed);
	if(!tree)return ENODEV;
	int result=gh_rm_discover_fdt(tree,out);
	if(result)return result;
	if(node)*node=(of_node){0};
	for(int offset=-1;(offset=fdt_next_node(tree,offset,NULL))>=0;){
		of_node candidate={.fdt=seed->fdt,.node=offset};
		uint64_t tx,rx;
		if(gh_rm_dt_caps(&candidate,&tx,&rx))continue;
		int parent=fdt_parent_offset(tree,offset);
		gh_rm_io_source source=parent>=0&&(!fdt_node_check_compatible(tree,parent,
			"qcom,gunyah-hypervisor")||!fdt_node_check_compatible(tree,parent,
			"qcom,haven-hypervisor"))?GH_RM_IO_SOURCE_DOWNSTREAM_DT:
			GH_RM_IO_SOURCE_MAINLINE_DT;
		if(source!=out->source_tag)continue;
		gh_rm_io_transport transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ;
		char*requested=of_read_string(&candidate,"gunyah,rm-transport",NULL);
		if(requested){
			if(!strcmp(requested,"mailbox"))transport=GH_RM_IO_TRANSPORT_MAILBOX_MSGQ;
			else if(strcmp(requested,"direct-msgq")){free(requested);continue;}
			free(requested);
		}
		if(transport!=out->transport)continue;
		unsigned irqs[2],count=0;
		irq_type types[2];
		if(of_irq_get_array(&candidate,irqs,types,2,&count))continue;
		if(count!=2||tx!=out->tx_cap||rx!=out->rx_cap||
			irqs[0]!=out->tx_virq||irqs[1]!=out->rx_virq)continue;
		out->tx_irq_type=types[0];out->rx_irq_type=types[1];
		if(node)*node=candidate;
		return 0;
	}
	return EPROTO;
}

static void mailbox_release(gh_device*dev){
	if(!dev)return;
	gh_rm_mailbox_release(&dev->mailbox_tx,&dev->mailbox_rx);
}

static int probe_fail(gh_device*dev,int result){
	if(!dev)return result;
	if(dev->rx_thread){irq_free_threaded(dev->rx_thread);dev->rx_thread=NULL;}
	mailbox_release(dev);
	return result;
}

int gh_rm_probe_test_late_failure(mbox_chan**tx,mbox_chan**rx){
	gh_device*dev=zalloc(sizeof(*dev));
	if(!dev)return ENOMEM;
	dev->mailbox_tx=tx?*tx:NULL;
	dev->mailbox_rx=rx?*rx:NULL;
	int result=probe_fail(dev,EIO);

	if (tx)
		*tx = dev->mailbox_tx;
	if (rx)
		*rx = dev->mailbox_rx;
	free(dev);
	return result;
}

int gh_rm_probe_test_teardown_race(mbox_chan*tx,mbox_chan*rx){
	gh_device*data=zalloc(sizeof(*data));
	if(!data)return ENOMEM;
	data->mailbox_tx=tx;
	data->mailbox_rx=rx;
	device dev={.data=data};
	data->abi.ops_mask=GH_ABI_PROXY;
	data->host.ops_mask=GH_ABI_PROXY;
	mutex_init(&data->rm.lock,"gunyah-test-rm");
	primary=data;
	int result=remove_device(&dev);
	if(primary==data)primary=NULL;
	test_host=NULL;
	free(data);
	return result;
}

static int recv_packet(void*data,void*packet,size_t*length,gh_rm_io_status*status){
	gh_device*dev=data;
	int result=gh_hyp_recv(&dev->hyp,dev->rx,packet,length,&dev->rx_status);
	if(status)*status=(gh_rm_io_status){.raw=dev->rx_status.raw,.valid=dev->rx_status.valid,
		.queue_ready=dev->rx_status.queue_ready};
	if(result&&result!=EAGAIN)log_info("msgq RX cap=0x%llx HVC valid=%u raw=0x%llx result=%d",
		(unsigned long long)dev->rx,dev->rx_status.valid,(unsigned long long)dev->rx_status.raw,result);
	return result;
}

static uint64_t now_ms(void*data){
	(void)data;
	return timer_read_milliseconds();
}

static void yield(void*data){
	(void)data;
	task_yield();
}

static bool vmid_reserved(void*data,uint16_t vmid){
	bool reserved=gh_rm_dt_vmid_reserved(&((gh_device*)data)->bound_node,vmid);
	if(reserved)log_error("RM returned DT-reserved VMID %u; refusing guest operations",vmid);
	return reserved;
}

bool gh_rm_probe_test_vmid_source(device*bound,const of_node*endpoint,uint16_t vmid){
	gh_device*data=zalloc(sizeof(*data));
	if(!data)return true;
	if(bound)data->bound_node=bound->of;
	if(endpoint)data->node=*endpoint;
	bool reserved=vmid_reserved(data,vmid);
	free(data);
	return reserved;
}

static const gh_rm_io io={.send=send_packet,.recv=recv_packet,.now=now_ms,.yield=yield,
	.vmid_reserved=vmid_reserved};

int gh_rm_dt_transport(of_node*node,const gh_hyp*hyp,gh_rm_io_transport*transport){
	if(!node||!hyp||!transport)return EINVAL;
	*transport=GH_RM_IO_TRANSPORT_UNKNOWN;
	fdt tree=of_node_get_fdt(node);
	int parent=tree?fdt_parent_offset(tree,node->node):-1;
	bool downstream=parent>=0&&(!fdt_node_check_compatible(tree,parent,
		"qcom,gunyah-hypervisor")||!fdt_node_check_compatible(tree,parent,
		"qcom,haven-hypervisor"));
	char*requested=of_read_string(node,"gunyah,rm-transport",NULL);
	bool mailbox=false;
	if(requested){
		if(!strcmp(requested,"mailbox"))mailbox=true;
		else if(!strcmp(requested,"direct-msgq"))mailbox=false;
		else{free(requested);return EINVAL;}
		free(requested);
	}
	if(mailbox){
		if(of_count_phandle_with_args(node,"mboxes","#mbox-cells")!=2){
			log_error("RM DT requests mailbox transport without TX/RX mboxes");
			*transport=GH_RM_IO_TRANSPORT_MAILBOX_MSGQ;
			return of_count_phandle_with_args(node,"mboxes","#mbox-cells")<2?ENOTSUP:EINVAL;
		}
		*transport=GH_RM_IO_TRANSPORT_MAILBOX_MSGQ;
		return 0;
	}
	if(downstream)log_info("RM downstream binding uses capability message queues");
	if(!(hyp->features[0]&GH_HYP_FEATURE_MSGQ)){
		log_error("RM DT requests direct msgq but hypervisor lacks msgq capability");
		return ENOTSUP;
	}
	*transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ;
	return 0;
}

static int assign_memory(void*data,uint64_t address,size_t size,uint64_t*owners,uint16_t guest,bool lend,bool reclaim){
#ifdef CONFIG_QCOM_SOC
	(void)data;
	qcom_scm_vmperm destination[2];
	unsigned n=0;
	if(reclaim||!lend)destination[n++]=(qcom_scm_vmperm){.vmid=QCOM_SCM_VMID_HLOS,.perm=QCOM_SCM_PERM_RWX};
	if(!reclaim)destination[n++]=(qcom_scm_vmperm){.vmid=guest<=0x3f?guest:0x3a,.perm=QCOM_SCM_PERM_RWX};
	return qcom_scm_assign_mem(address,size,owners,destination,n);
#else
	(void)data;(void)address;(void)size;(void)owners;(void)guest;(void)lend;(void)reclaim;
	return ENOTSUP;
#endif
}

static int run_vcpu(void*data,uint64_t cap,const uint64_t resume[3],gh_run_reply*reply){
	uintn_t flags=irq_save();
	arm_enable_irq();
	int result=gh_hyp_run(&((gh_device*)data)->hyp,cap,resume,reply);
	irq_restore(flags);
	return result;
}

static int send_bell(void*data,uint64_t cap,uint64_t flags){
	return gh_hyp_bell(&((gh_device*)data)->hyp,cap,flags);
}

static int unmap_memory(void*data,uint64_t space,uint64_t extent,uint64_t address,uint32_t flags,uint64_t physical,size_t size){
	return gh_hyp_unmap(&((gh_device*)data)->hyp,space,extent,address,flags,physical,size);
}

static int donate_memory(void*data,uint32_t flags,uint64_t from,uint64_t to,uint64_t physical,size_t size){
	return gh_hyp_donate(&((gh_device*)data)->hyp,flags,from,to,physical,size);
}

static int create_irq(void*data,uint32_t virq,irq_handler handler,void*arg,gh_irq*out){
	gh_device*dev=data;
	of_node parent;
	if(!gh_rm_virq_valid(virq))return EINVAL;
	int result=of_irq_get_parent(&dev->node,&parent);
	if(result)return result;
	irq_fwspec spec={.fdt=of_node_get_fdt(&parent),.node=parent.node,.param_count=3,
		.param={virq>=4096?2:0,virq>=4096?virq-4096:virq-32,IRQ_TYPE_EDGE_RISING}};
	return gh_irq_request(&spec,handler,arg,out);
}

int gh_irq_request(const irq_fwspec*spec,irq_handler handler,void*arg,gh_irq*out){
	if(!spec||!out||!handler)return EINVAL;
	irq_domain*domain=irq_domain_find(spec->fdt,spec->node);
	if(!domain)return EPROBE_DEFER;
	irq_type type;
	uint64_t hwirq;
	int result=irq_domain_translate(domain,spec,&hwirq,&type);
	if(result)return result;
	result=irq_domain_create_mapping_owned(domain,hwirq,type,&out->irq,&out->owned);
	if(result)return result;
	result=irq_register_exclusive(out->irq,handler,arg,"gunyah-vcpu");
	bool registered=!result;
	if(!result)result=irq_set_type(out->irq,type);
	if(!result)result=irq_set_enabled_checked(out->irq,true);
	if(result){
		int cleanup=registered?irq_unregister_handler(out->irq,handler,arg):0;
		if(!cleanup&&out->owned)cleanup=irq_domain_dispose_mapping(out->irq);
		if(cleanup)return EOWNERDEAD;
	}
	return result;
}

int gh_irq_release(const gh_irq*irq,irq_handler handler,void*arg){
	int result=irq_unregister_handler(irq->irq,handler,arg);
	if(result)return result;
	return irq->owned?irq_domain_dispose_mapping(irq->irq):0;
}

static int release_irq(void*data,const gh_irq*irq,irq_handler handler,void*arg){
	(void)data;
	return gh_irq_release(irq,handler,arg);
}

static const gh_host_ops host_ops={
	.assign=assign_memory,.run=run_vcpu,.bell=send_bell,.irq_create=create_irq,.irq_release=release_irq,
	.unmap=unmap_memory,.donate=donate_memory,
};

static void receive_irq(unsigned irq,void*data){
	(void)irq;
	gh_device*dev=data;
	if(mutex_lock_uninterruptible(&dev->rm.lock))return;
	int result=gh_rm_poll(&dev->rm);
	if(result&&result!=EAGAIN){
		for(gh_rm_vm*vm=dev->rm.vms;vm;vm=vm->next){
			vm->uncertain=true;
			if(vm->changed)vm->changed(vm);
		}
		log_error("RM receive channel quarantined: %s",strerror(result));
	}
	mutex_unlock(&dev->rm.lock);
}

gh_host*gh_host_get(virt_engine_kind kind){
	if(mutex_lock(&primary_lock))return NULL;
	gh_host*host=primary?&primary->host:test_host;
	if(host&&primary&&!(primary->abi.ops_mask&GH_ABI_PROXY))host=NULL;
	if(host&&kind!=VIRT_ENGINE_AUTO){
		bool downstream=host->abi?host->abi->kind==VIRT_ENGINE_GUNYAH_DOWNSTREAM:host->legacy;
		if((kind==VIRT_ENGINE_GUNYAH_UPSTREAM&&downstream)||
			(kind==VIRT_ENGINE_GUNYAH_DOWNSTREAM&&!downstream))host=NULL;
	}
	if(host)__atomic_add_fetch(&host->refs,1,__ATOMIC_RELAXED);
	mutex_unlock(&primary_lock);
	return host;
}

void gh_host_put(gh_host*host){
	if(host)__atomic_sub_fetch(&host->refs,1,__ATOMIC_RELEASE);
}

int gh_host_test_install(gh_host*host){
	if(!host||!fdt_address||fdt_node_check_compatible(fdt_address,0,"linux,dummy-virt"))return ENOTSUP;
	int result=mutex_lock(&primary_lock);
	if(result)return result;
	if(primary||test_host)result=EBUSY;
	else{
		test_host=host;
		if(!host->ops_mask)host->ops_mask=GH_ABI_MSGQ|GH_ABI_PROXY|GH_ABI_BELL|
			GH_ABI_SHARE|GH_ABI_LEND|GH_ABI_MMIO;
		__atomic_add_fetch(&host->refs,1,__ATOMIC_RELAXED);
	}
	mutex_unlock(&primary_lock);
	return result;
}

int gh_host_test_remove(gh_host*host){
	if(!host)return EINVAL;
	int result=mutex_lock(&primary_lock);
	if(result)return result;
	if(test_host!=host)result=ENOENT;
	else{
		test_host=NULL;
		__atomic_sub_fetch(&host->refs,1,__ATOMIC_RELEASE);
	}
	mutex_unlock(&primary_lock);
	return result;
}

static int validate_endpoint(device*dev){
	gh_device*data=dev?dev->data:NULL;
	if(!data||!data->endpoint.tx_cap||!data->endpoint.rx_cap||
		data->endpoint.tx_cap==UINT64_MAX||data->endpoint.rx_cap==UINT64_MAX||
		data->endpoint.tx_cap==data->endpoint.rx_cap)return EPROTO;
	data->tx=data->endpoint.tx_cap;
	data->rx=data->endpoint.rx_cap;
	data->bound_node=dev->of;
	data->node=data->endpoint_node.fdt?data->endpoint_node:dev->of;
	data->io=io;
	data->io.source_tag=data->endpoint.source_tag;
	data->io.capabilities=data->hyp.features[0];
	data->io.transport=data->endpoint.transport;
	int result=0;
	if(data->io.transport==GH_RM_IO_TRANSPORT_UNKNOWN&&data->endpoint_node.fdt)
		result=gh_rm_dt_transport(&data->endpoint_node,&data->hyp,&data->io.transport);
	else if(data->io.transport==GH_RM_IO_TRANSPORT_UNKNOWN){
		if(!(data->hyp.features[0]&GH_HYP_FEATURE_MSGQ))result=ENOTSUP;
		else data->io.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ;
	}
	else if(data->io.transport==GH_RM_IO_TRANSPORT_DIRECT_MSGQ&&
		!(data->hyp.features[0]&GH_HYP_FEATURE_MSGQ))result=ENOTSUP;
	if(result){
		dev_err(dev,"RM transport selection failed: %s",strerror(result));
		return result;
	}
	if(data->io.transport==GH_RM_IO_TRANSPORT_MAILBOX_MSGQ){
		device*selected=endpoint_device(dev,&data->endpoint_node);
		if(!selected){
			device_defer_supplier(dev,&data->endpoint_node,"gunyah-rm-endpoint");
			return EPROBE_DEFER;
		}
		result=mailbox_setup(data,dev,selected);
		if(result){
			dev_err(dev,"RM mailbox transport unavailable: %s",strerror(result));
			return result;
		}
		data->io.send=mailbox_send_packet;
		data->io.recv=mailbox_recv_packet;
	}
	data->tx_status=(gh_hyp_status){0};
	data->rx_status=(gh_hyp_status){0};
	gh_rm_init(&data->rm,&data->io,data);
	uint16_t vmid;
	result=gh_rm_query_vmid(&data->rm,&vmid);
	if(result&&data->io.transport==GH_RM_IO_TRANSPORT_MAILBOX_MSGQ)mailbox_release(data);
	dev_dbg(dev,"RM candidate TX=0x%llx RX=0x%llx GET_VMID: %s",
		(unsigned long long)data->tx,(unsigned long long)data->rx,result?strerror(result):"validated");
	dev_dbg(dev,"RM candidate TX HVC valid=%u raw=0x%llx RX HVC valid=%u raw=0x%llx RM error valid=%u raw=0x%x",
		data->tx_status.valid,(unsigned long long)data->tx_status.raw,
		data->rx_status.valid,(unsigned long long)data->rx_status.raw,
		data->rm.reply_error_valid,data->rm.reply_error);
	if(result)dev_err(dev,"RM candidate validation failed; transport remains unbound");
	else dev_info(dev,"RM candidate validated self VMID %u",vmid);
	return result;
}

static bool probe_cache_hit(const gh_device*data){
	return data&&data->attempted&&data->probe_result&&data->probe_result!=EPROBE_DEFER;
}

static void probe_record_result(gh_device*data,int result){
	data->attempted=result!=EPROBE_DEFER;
	data->probe_result=result;
}

static int probe(device*dev);

/* A hypervisor node with an RM child starts as its container; without one it does not. */
int gh_rm_probe_test_container(void){
	static uint8_t tree[1024] __attribute__((aligned(8)));
	gh_device*data;
	int result=0;
	if(fdt_create_empty_tree(tree,sizeof(tree)))return ENOMEM;
	int parent=fdt_add_subnode(tree,0,"hypervisor");
	if(parent<0||fdt_setprop_string(tree,parent,"compatible","qcom,gunyah-hypervisor"))return ENOMEM;
	int child=fdt_add_subnode(tree,parent,"qcom,resource-manager-rpc");
	if(child<0||fdt_setprop_string(tree,child,"compatible","qcom,resource-manager"))return ENOMEM;
	if(!(data=zalloc(sizeof(*data))))return ENOMEM;
	fdt ptr=tree;
	device dev={0};
	dev.data=data;
	dev.of=(of_node){.fdt=&ptr,.node=parent};
	if(probe_check(&dev)||!data->container||probe(&dev)||remove_device(&dev))result=EPROTO;
	else if(fdt_del_node(tree,fdt_subnode_offset(tree,parent,"qcom,resource-manager-rpc")))result=ENOMEM;
	else{
		memzero(data,sizeof(*data));
		dev.of=(of_node){.fdt=&ptr,.node=fdt_path_offset(tree,"/hypervisor")};
		(void)probe_check(&dev);
		if(data->container)result=EPROTO;
	}
	free(data);
	return result;
}

static unsigned bad_boot_errors;

static bool bad_boot_capture(log_level level,const char*text,size_t length,void*data){
	(void)length,(void)data;
	if(level<=LOG_ERROR&&text&&strstr(text,"unreadable /qcom,gunyah-")&&strstr(text," (16 bytes)")&&
		strstr(text,"/hypervisor/rm"))
		bad_boot_errors++;
	return true;
}

/*
 * A boot description the RM cannot read stops probe_check with EPROTO and one
 * dev_err that names it; probing again only reports another reason.
 */
int gh_rm_probe_test_bad_boot_info(void){
	static uint8_t tree[1024] __attribute__((aligned(8)));
	static const uint8_t bad[16]={0};
	gh_device*data;
	int result=0;
	if(fdt_create_empty_tree(tree,sizeof(tree)))return ENOMEM;
	int parent=fdt_add_subnode(tree,0,"hypervisor");
	if(parent<0||fdt_setprop_string(tree,parent,"compatible","qcom,gunyah-hypervisor"))return ENOMEM;
	int child=fdt_add_subnode(tree,parent,"rm");
	if(child<0||fdt_setprop_string(tree,child,"compatible","qcom,resource-manager"))return ENOMEM;
	if(fdt_setprop(tree,0,"qcom,gunyah-boot-info",bad,sizeof(bad)))return ENOMEM;
	if(!(data=zalloc(sizeof(*data))))return ENOMEM;
	fdt ptr=tree;
	device dev={0};
	dev.data=data;
	dev.of=(of_node){.fdt=&ptr,.node=fdt_path_offset(tree,"/hypervisor/rm")};
	bad_boot_errors=0;
	log_backend*backend=log_register_flush_cb_no_replay("gunyah-boot-test",LOG_ERROR,bad_boot_capture,NULL);
	if(!backend)result=ENOMEM;
	else{
		for(unsigned i=0;i<2&&!result;i++)
			if(probe_check(&dev)!=EPROTO||bad_boot_errors!=1)result=EPROTO;
		if(!result&&(fdt_delprop(tree,0,"qcom,gunyah-boot-info")||
			fdt_setprop(tree,0,"qcom,gunyah-rm-dtbo",bad,sizeof(bad))))result=ENOMEM;
		dev.of.node=fdt_path_offset(tree,"/hypervisor/rm");
		for(unsigned i=0;i<2&&!result;i++)
			if(probe_check(&dev)!=EPROTO||bad_boot_errors!=2)result=EPROTO;
		(void)log_unregister_flush_cb(backend);
	}
	free(data);
	return result;
}

static unsigned conflict_rejects,conflict_candidates;
static char conflict_expect[96];

static bool conflict_capture(log_level level,const char*text,size_t length,void*data){
	(void)length,(void)data;
	if(level>LOG_ERROR||!text)return true;
	if(strstr(text,conflict_expect)&&strstr(text,"(errno "))conflict_rejects++;
	if(strstr(text,"RM candidate /hypervisor/qcom,resource-manager-rpc@")&&strstr(text,"TX=0x"))conflict_candidates++;
	return true;
}

/* Conflicting RM candidates stop every probe_check, the first with one dev_err and one line per candidate. */
int gh_rm_probe_test_conflict(of_node*node,const char*step,unsigned candidates){
	gh_device*data=zalloc(sizeof(*data));
	int result=0;
	if(!data)return ENOMEM;
	device dev={0};
	dev.data=data;
	dev.of=*node;
	char path[64];
	if(fdt_get_path(of_node_get_fdt(node),node->node,path,sizeof(path)))return EINVAL;
	snprintf(conflict_expect,sizeof(conflict_expect),"%s: RM %s failed",path,step);
	conflict_rejects=conflict_candidates=0;
	log_backend*backend=log_register_flush_cb_no_replay("gunyah-conflict-test",LOG_ERROR,conflict_capture,NULL);
	if(!backend)result=ENOMEM;
	else{
		for(unsigned i=0;i<2&&!result;i++){
			int checked=probe_check(&dev);
			if(!checked||checked==ENODEV||conflict_rejects!=1||conflict_candidates!=candidates)result=EPROTO;
		}
		(void)log_unregister_flush_cb(backend);
	}
	free(data);
	return result;
}

/* A refusal is an error again once the conflict was gone, or lists other candidates. */
int gh_rm_probe_test_refused_again(of_node*node,of_node*other){
	fdt tree=of_node_get_fdt(node);
	gh_device*data;
	fdt64_t conflict[2],changed[2],agreed[2];
	uint64_t tx,rx;
	char path[64];
	int length,result=0;
	const void*reg=fdt_getprop(tree,other->node,"reg",&length);
	if(!reg||length!=(int)sizeof(conflict)||gh_rm_dt_caps(node,&tx,&rx)||
		fdt_get_path(tree,node->node,path,sizeof(path)))return EINVAL;
	memcpy(conflict,reg,sizeof(conflict));
	changed[0]=conflict[0];
	changed[1]=cpu_to_fdt64(fdt64_to_cpu(conflict[1])+8);
	agreed[0]=cpu_to_fdt64(tx);
	agreed[1]=cpu_to_fdt64(rx);
	const struct{
		const fdt64_t*reg;
		bool refused;
		unsigned rejects;
	}steps[]={
		{conflict,true,1},{agreed,false,1},{conflict,true,2},{conflict,true,2},{changed,true,3},{changed,true,3},
	};
	if(!(data=zalloc(sizeof(*data))))return ENOMEM;
	device dev={0};
	dev.data=data;
	dev.of=*node;
	snprintf(conflict_expect,sizeof(conflict_expect),"%s: RM discovery failed",path);
	conflict_rejects=conflict_candidates=0;
	log_backend*backend=log_register_flush_cb_no_replay("gunyah-again-test",LOG_ERROR,conflict_capture,NULL);
	if(!backend)result=ENOMEM;
	for(size_t i=0;i<ARRAY_SIZE(steps)&&!result;i++){
		if(fdt_setprop(tree,other->node,"reg",steps[i].reg,sizeof(conflict)))result=EIO;
		else if((probe_check(&dev)==EPROTO)!=steps[i].refused||conflict_rejects!=steps[i].rejects)result=EPROTO;
	}
	if(backend)(void)log_unregister_flush_cb(backend);
	if(fdt_setprop(tree,other->node,"reg",conflict,sizeof(conflict))&&!result)result=EIO;
	free(data);
	return result;
}

static int gh_rm_claim_primary(device*dev){
	gh_device*data=dev->data;
	int result=mutex_lock_uninterruptible(&primary_lock);
	if(result)return result;
	if(primary)result=EBUSY;
	else primary=data;
	mutex_unlock(&primary_lock);
	if(result)dev_err(dev,"RM %s primary claim failed: %s (errno %d)",
		dev->id,strerror(result),result);
	return result;
}

typedef struct gh_primary_lock_test{
	completion entered;
	completion probe_entered;
	completion probe_done;
	completion release;
	device dev;
	int probe_result;
	bool claim;
}gh_primary_lock_test;

static int gh_primary_lock_test_worker(void*arg){
	gh_primary_lock_test*test=arg;
	if(mutex_lock_uninterruptible(&primary_lock))return EIO;
	complete(&test->entered);
	if(wait_for_completion_timeout(&test->release,1000)){
		mutex_unlock(&primary_lock);
		return ETIMEDOUT;
	}
	mutex_unlock(&primary_lock);
	return 0;
}

static int gh_primary_lock_test_probe(void*arg){
	gh_primary_lock_test*test=arg;
	complete(&test->probe_entered);
	test->probe_result=test->claim?gh_rm_claim_primary(&test->dev):probe_check(&test->dev);
	complete(&test->probe_done);
	return 0;
}

/* The probe path must not steal a lock when an ordinary signal is pending. */
static int gh_rm_probe_test_lock(of_node*node,bool claim){
	gh_primary_lock_test test={.probe_result=EIO};
	gh_device*data;
	task*holder=NULL,*probe=NULL;
	uintn_t flags;
	gh_device*saved_primary;
	int result=EIO,holder_code=EIO,probe_code=EIO;
	int probe_wait=EIO;
	bool holder_started=false,probe_started=false;
	bool primary_saved=false;
	bool probe_finished_early=false;
	if(!node||!node->fdt)return EINVAL;
	if(!(data=zalloc(sizeof(*data))))return ENOMEM;
	test.dev=(device){.data=data,.of=*node};
	test.claim=claim;
	completion_init(&test.entered,"gunyah-primary-lock-test");
	completion_init(&test.probe_entered,"gunyah-primary-probe-test");
	completion_init(&test.probe_done,"gunyah-primary-probe-done");
	completion_init(&test.release,"gunyah-primary-lock-release");
	holder=task_create_kernel_ex("gunyah-primary-lock-test",
		gh_primary_lock_test_worker,&test,TASK_PRIORITY_DEFAULT,false);
	probe=task_create_kernel_ex("gunyah-primary-probe-test",
		gh_primary_lock_test_probe,&test,TASK_PRIORITY_DEFAULT,false);
	if(!holder||!probe){
		result=ENOMEM;
		goto out;
	}
	probe->signals=signal_state_new();
	if(!probe->signals){
		result=ENOMEM;
		goto out;
	}
	flags=spinlock_lock_irqsave(&probe->signals->lock);
	probe->signals->pending|=sigmask(SIGUSR1);
	spinlock_unlock_irqrestore(&probe->signals->lock,flags);
	if(mutex_lock_uninterruptible(&primary_lock)){
		result=EIO;
		goto out;
	}
	saved_primary=primary;
	primary=NULL;
	mutex_unlock(&primary_lock);
	primary_saved=true;
	if(task_start(holder))goto out_restore;
	holder_started=true;
	if(wait_for_completion_timeout(&test.entered,1000))goto out_restore;
	if(task_start(probe))goto out_restore;
	probe_started=true;
	if(wait_for_completion_timeout(&test.probe_entered,1000))goto out_restore;
	probe_wait=wait_for_completion_timeout(&test.probe_done,100);
	probe_finished_early=probe_wait==0;
	result=probe_finished_early?EPROTO:0;
out_restore:
	out:
	if(holder_started)complete(&test.release);
	if(holder_started&&task_join(holder,&holder_code))result=EIO;
	if(probe_started&&task_join(probe,&probe_code))result=EIO;
	if(holder_started&&holder_code)result=EIO;
	if(probe_started&&probe_code)result=EIO;
	if(!probe_started||!holder_started)result=EBUSY;
	if(probe_started&&!probe_finished_early&&probe_wait!=ETIMEDOUT)result=EIO;
	if(probe_started&&!probe_finished_early&&test.probe_result)result=EPROTO;
	if(primary_saved){
		if(mutex_lock_uninterruptible(&primary_lock))result=EIO;
		else{
			gh_device*expected=test.claim?data:NULL;
			if(primary!=expected)result=EPROTO;
			primary=saved_primary;
			mutex_unlock(&primary_lock);
		}
	}
	if(holder&&!holder_started)task_free(holder);
	if(probe&& !probe_started)task_free(probe);
	free(data);
	return result;
}

int gh_rm_probe_test_lock_interrupt(of_node*node){
	return gh_rm_probe_test_lock(node,false);
}

int gh_rm_probe_test_claim_lock_interrupt(of_node*node){
	return gh_rm_probe_test_lock(node,true);
}

int gh_rm_probe_test_defer_retry(void){
	gh_device data={.attempted=true,.probe_result=EPROBE_DEFER};
	if(probe_cache_hit(&data))return EPROTO;
	probe_record_result(&data,0);
	return probe_cache_hit(&data)?EPROTO:0;
}

static int probe(device*dev){
	gh_device*data=dev->data;
	if(data->container)return 0;
	if(probe_cache_hit(data))return data->probe_result;
	int result;
	log_info("identifying hypervisor for RM");
	result=gh_hyp_identify(&data->hyp,false);
	if(result)return result;
	data->ident=data->hyp.ident;
	result=gh_abi_from_ident(&data->ident,&data->abi);
	if(result)return result;
	fdt tree=of_node_get_fdt(&dev->of);
	data->endpoint=(gh_rm_endpoint){0};
	data->endpoint_node=(of_node){0};
	bool found=false;
	if(data->hyp.ops&&data->hyp.ops->find_info){
		uint64_t address=0;size_t size=0;
		result=data->hyp.ops->find_info(&data->hyp.ident,&address,&size);
		if(!result){
			uintn_t mapping=mm_map_kernel_phy_mem(address,size,MEM_FIRMWARE,
				(memory_map_flags){.num=MEM_FLAG_READABLE});
			if(!mapping)return ENOMEM;
			result=gh_rm_parse_info_area((const void*)mapping,size,&data->endpoint);
			int unmap=mm_unmap_virt(mapping,size);
			if(!result&&unmap)result=unmap;
			if(!result)found=true;
			else if(result!=ENODEV)return result;
		}else if(result!=ENOTSUP&&result!=ENODEV)return result;
	}
	if(!found){
		result=gh_rm_discover_live_endpoint(&dev->of,&data->endpoint,&data->endpoint_node);
		if(!result)found=true;
		else if(result!=ENODEV)return result;
	}
	if(!found){
		result=discover_boot_dtbo(tree,&data->endpoint);
		if(result)return result;
		found=true;
	}
	if(!found)return ENODEV;
	probe_record_result(data,validate_endpoint(dev));
	if(data->probe_result){
		mailbox_release(data);
		return data->probe_result;
	}
	data->host=(gh_host){.rm=&data->rm,.ops=&host_ops,.data=data,.legacy=data->hyp.legacy,
		.extents=!data->hyp.legacy&&(data->hyp.features[0]&BIT(6)),.doorbells=data->hyp.features[0]&BIT(1),
		.ops_mask=data->abi.ops_mask,.abi=&data->abi,
		.initial_owners=UINT64_C(1)<<QCOM_SCM_VMID_HLOS};
	unsigned irq;
	irq_type type;
	irq=data->endpoint.rx_virq;
	type=data->endpoint.rx_irq_type?:IRQ_TYPE_EDGE_RISING;
	if(irq)result=0;
	else result=of_irq_get(&data->node,1,&irq,&type);
	if(result){dev_err(dev,"RM RX IRQ lookup failed: %s",strerror(result));goto fail;}
	result=irq_set_type(irq,type);
	if(result){dev_err(dev,"RM RX IRQ %u type setup failed: %s",irq,strerror(result));goto fail;}
	data->rx_thread=irq_request_threaded(irq,NULL,receive_irq,data,"gunyah-rm",0);
	if(!data->rx_thread){
		result=errno?:ENOMEM;
		dev_err(dev,"RM RX IRQ %u request failed: %s",irq,strerror(result));
		goto fail;
	}
	result=gh_rm_claim_primary(dev);
	if(result)goto fail;
	log_info("hypervisor API v%u (entry=%u), RM RPC v1 available",(unsigned)(data->hyp.api&0x3fff),
		(unsigned)data->ident.entry);
	return 0;
fail:
	return probe_fail(data,result);
}

static int remove_device(device*dev){
	gh_device*data=dev->data;
	if(data->container)return 0;
	int result=mutex_lock_uninterruptible(&primary_lock);
	if(result)return result;
	result=mutex_lock_uninterruptible(&data->rm.lock);
	if(result){mutex_unlock(&primary_lock);return result;}
	if(data->rm.vms||data->rm.poisoned||__atomic_load_n(&data->host.refs,__ATOMIC_ACQUIRE))result=EBUSY;
	mutex_unlock(&data->rm.lock);
	if(result)dev_err(dev,"RM %s removal refused: %s (errno %d)",
		dev->id,strerror(result),result);
	if(!result){
		if(data->rx_thread){irq_free_threaded(data->rx_thread);data->rx_thread=NULL;}
		mailbox_release(data);
		if(primary==data)primary=NULL;
		data->refused=NULL;
	}
	mutex_unlock(&primary_lock);
	return result;
}

typedef struct gh_error_log_test{
	bool claim;
	bool remove;
}gh_error_log_test;

static bool gh_error_log_capture(
	log_level level,const char*text,size_t length,void*arg
){
	gh_error_log_test*test=arg;
	(void)length;
	if(level>LOG_ERROR||!text)return true;
	if(strstr(text,"RM gunyah-error-test primary claim failed")&&
		strstr(text,"errno 16"))test->claim=true;
	if(strstr(text,"RM gunyah-error-test removal refused")&&
		strstr(text,"errno 16"))test->remove=true;
	return true;
}

int gh_rm_probe_test_error_logs(void){
	gh_device*data=zalloc(sizeof(*data));
	device dev={.data=data};
	gh_device*saved_primary;
	gh_error_log_test test={0};
	log_backend*backend;
	int result=0;
	if(!data)return ENOMEM;
	strcpy(dev.id,"gunyah-error-test");
	gh_rm_init(&data->rm,NULL,data);
	backend=log_register_flush_cb_no_replay(
		"gunyah-error-test",LOG_ERROR,gh_error_log_capture,&test
	);
	if(!backend){
		free(data);
		return ENOMEM;
	}
	if(mutex_lock_uninterruptible(&primary_lock))result=EIO;
	else{
		saved_primary=primary;
		primary=data;
		mutex_unlock(&primary_lock);
		if(gh_rm_claim_primary(&dev)!=EBUSY)result=EPROTO;
		if(mutex_lock_uninterruptible(&primary_lock))result=EIO;
		else{
			primary=saved_primary;
			mutex_unlock(&primary_lock);
		}
	}
	data->rm.vms=(gh_rm_vm*)1;
	if(!result){
		if(mutex_lock_uninterruptible(&primary_lock))result=EIO;
		else{
			saved_primary=primary;
			primary=data;
			mutex_unlock(&primary_lock);
			if(remove_device(&dev)!=EBUSY)result=EPROTO;
			if(mutex_lock_uninterruptible(&primary_lock))result=EIO;
			else{
				primary=saved_primary;
				mutex_unlock(&primary_lock);
			}
		}
	}
	(void)log_unregister_flush_cb(backend);
	if(!test.claim||!test.remove)result=EPROTO;
	free(data);
	return result;
}

static int probe_diagnostic(void){
	if(!fdt_address)return ENOENT;
	int node=-1;
	while((node=fdt_next_node(fdt_address,node,NULL))>=0){
		bool resource=gh_rm_dt_is_resource_manager(fdt_address,node);
		bool hypervisor=gh_rm_dt_is_hypervisor(fdt_address,node);
		if(!resource&&!hypervisor)continue;
		if(hypervisor&&gh_rm_dt_has_child(fdt_address,node))continue;
		device*dev=device_find_by_node(fdt_address,node);
		if(!dev)return ENODEV;
		gh_device*data=dev->data;
		if(data&&probe_cache_hit(data))return data->probe_result;
		return dev->status==DEVICE_STARTED?0:driver_call_probe(dev);
	}
	return ENOENT;
}

static int rm_diagnostic(bool allocate,bool inventory){
	if(!timer_is_initialized()||!sched_can_block()||!irq_is_ready())return EWOULDBLOCK;
	int result=probe_diagnostic();
	if(result)return result;
	result=mutex_lock(&primary_lock);
	if(result)return result;
	gh_device*dev=primary;
	if(!dev){
		result=ENODEV;
		goto done;
	}
	log_info("RM qualification entry=%u source=%u transport=%u caps=0x%llx features=0x%llx/0x%llx/0x%llx",
		(unsigned)dev->ident.entry,(unsigned)dev->rm.source_tag,(unsigned)dev->rm.transport,
		(unsigned long long)dev->abi.ops_mask,(unsigned long long)dev->hyp.features[0],
		(unsigned long long)dev->hyp.features[1],(unsigned long long)dev->hyp.features[2]);
	uint16_t vmid=dev->rm.self_vmid;
	if(vmid==UINT16_MAX)result=gh_rm_query_vmid(&dev->rm,&vmid);
	if(result)goto done;
	log_info("RM RPC v1 reply validated, primary VMID %u",vmid);
	if(inventory){
		gh_rm_resource*items=NULL;
		unsigned count=0,cpus=0,ranges=0;
		result=gh_rm_query_resources(&dev->rm,&items,&count);
		if(result){log_info("own RM resource query: %s",strerror(result));goto done;}
		log_info("RM reports self VMID %u; peer coverage is limited to own resources",vmid);
		for(unsigned i=0;i<count;i++){
			gh_rm_resource*r=&items[i];
			bool seen=false;
			for(unsigned j=0;j<i;j++)if(items[j].partner==r->partner)seen=true;
			if(!seen&&r->partner&&r->partner!=UINT16_MAX&&r->partner!=vmid)
				log_info("RM reports peer VMID %u",r->partner);
			log_debug("own resource type=%u label=%u partner=%u cap=0x%llx irq=%u base=0x%llx size=0x%llx",
				r->type,r->label,r->partner,(unsigned long long)r->cap,r->irq,
				(unsigned long long)r->base,(unsigned long long)r->size);
			if(r->type==4)cpus++;
			if(r->size)ranges++;
		}
		log_info("own RM resources: %u entries, %u vCPUs, %u address ranges",count,cpus,ranges);
		free(items);
	}
	if(!allocate)goto done;
	result=gh_rm_vm_alloc(&dev->rm,&dev->diagnostic_vm);
	if(result)goto done;
	log_info("empty VM %u allocated",dev->diagnostic_vm.vmid);
	result=gh_rm_vm_dealloc(&dev->diagnostic_vm);
	if(!result)log_info("empty VM deallocated; no host memory shared or lent");
done:
	mutex_unlock(&primary_lock);
	return result;
}

int gh_rm_diagnostic(void){
	int result=rm_diagnostic(true,false);
	return result==ENOENT?ENODEV:result;
}

int gh_identify_diagnostic(bool inventory){
	gh_hyp hyp={0};
	int result=gh_hyp_identify(&hyp,false);
	if(result==ENODEV)result=gh_hyp_identify(&hyp,true);
	if(result==ENODEV){log_info("Gunyah identify unavailable");return result;}
	log_info("identify %s API=0x%llx version=%u features=0x%llx/0x%llx/0x%llx",
		hyp.legacy?"downstream":"SMCCC",(unsigned long long)hyp.api,(unsigned)(hyp.api&0x3fff),
		(unsigned long long)hyp.features[0],(unsigned long long)hyp.features[1],
		(unsigned long long)hyp.features[2]);
	if(result)return result;
	result=rm_diagnostic(false,inventory);
	if(result==ENOENT){
		log_info("RM transport unavailable in device tree; identification only");
		return 0;
	}
	return result;
}

static of_match matches[]={
	{"gunyah-hypervisor",NULL},
	{"qcom,gunyah-hypervisor",NULL},
	{"qcom,haven-hypervisor",NULL},
	{"gunyah-resource-manager",NULL},
	{"qcom,resource-manager-1-0",NULL},
	{"qcom,resource-manager",NULL},
	{NULL,NULL},
};

static driver rm_driver={
	.id="gunyah-rm",
	.name="Gunyah resource manager",
	.type=DRIVER_GENERIC,
	.features={.irq=true},
	.data_size=sizeof(gh_device),
	.probe_check=probe_check,
	.probe=probe,
	.remove=remove_device,
	.of=matches,
};

REGISTER_DRIVER(rm_driver);
