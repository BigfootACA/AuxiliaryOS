/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm GLINK native transport over shared memory, derived from Linux
 * qcom_glink_smem.c.
 */

#define TAG "qcom-glink-smem"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/mailbox.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/soc/qcom/glink.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<platform.h>
#include"qcom-glink-smem.h"
#include"qcom-glink-native/protocol.h"

#define GLINK_SMEM_DESCRIPTOR_ITEM 478U
#define GLINK_SMEM_TX_FIFO_ITEM    479U
#define GLINK_SMEM_RX_FIFO_ITEM    480U
#define GLINK_SMEM_DESCRIPTOR_SIZE 32U
#define GLINK_SMEM_FIFO_SIZE       (16U*1024U)
#define GLINK_SMEM_ALIGNMENT       8U
#define GLINK_SMEM_FULL_RESERVE    8U
#define GLINK_SMEM_BLOCKED_RESERVE 8U

struct qcom_glink_smem{
	device dev;
	of_node node;
	qcom_glink*glink;
	glink_smem_pipe*rx;
	glink_smem_pipe*tx;
	mbox_client mbox_client;
	mbox_chan*mbox;
	completion rx_event;
	task*rx_worker;
	unsigned irq;
	irq_type irq_type;
	void*irq_reg;
	void*irq_mapping;
	uint32_t irq_mask;
	uint32_t remote_pid;
	bool direct_kick;
	bool irq_registered;
	bool irq_pending;
	bool stopping;
};

static uint32_t smem_bswap32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

#define smem_cpu_to_le32(_value) smem_bswap32((uint32_t)(_value))
#define smem_le32_to_cpu(_value) smem_bswap32((uint32_t)(_value))

static uint32_t smem_load_index(volatile uint32_t*index,int order){
	return smem_le32_to_cpu(__atomic_load_n(index,order));
}

static void smem_store_index(volatile uint32_t*index,uint32_t value,int order){
	__atomic_store_n(index,smem_cpu_to_le32(value),order);
}

static bool smem_pipe_valid(const glink_smem_pipe*pipe){
	return pipe&&pipe->edge&&pipe->head&&pipe->tail&&pipe->fifo&&
		pipe->native.length>=GLINK_SMEM_ALIGNMENT&&
		(pipe->native.length%GLINK_SMEM_ALIGNMENT)==0;
}

static bool smem_tx_indices_valid(
	glink_smem_pipe*pipe,uint32_t head,uint32_t tail
){
	if(head<pipe->native.length&&tail<pipe->native.length&&
		!(head%GLINK_SMEM_ALIGNMENT)&&!(tail%GLINK_SMEM_ALIGNMENT))return true;
	if(!__atomic_exchange_n(
		&pipe->tx_index_error_reported,true,__ATOMIC_ACQ_REL
	))dev_error(
		&pipe->edge->dev,"invalid GLINK TX FIFO indices %#x/%#x",head,tail
	);
	return false;
}

static int smem_rx_acquire_fifo(glink_smem_pipe*pipe){
	void*fifo;
	size_t length=0;
	if(pipe->fifo)return 0;
	fifo=qcom_smem_get(pipe->edge->remote_pid,GLINK_SMEM_RX_FIFO_ITEM,&length);
	if(!fifo)return errno?:ENXIO;
	if(length<GLINK_SMEM_ALIGNMENT||length>UINT32_MAX||(length%GLINK_SMEM_ALIGNMENT)!=0)return EINVAL;
	pipe->fifo=fifo,pipe->native.length=length;
	return 0;
}

static size_t smem_rx_avail(qcom_glink_pipe*native){
	glink_smem_pipe*pipe=container_of(native,glink_smem_pipe,native);
	uint32_t head,tail;
	int r;
	if((r=smem_rx_acquire_fifo(pipe))!=0){
		if(r!=ENOENT&&r!=ENXIO&&r!=EPROBE_DEFER)
				dev_warn(&pipe->edge->dev,"failed to acquire GLINK RX FIFO: %s",strerror(r));
		return 0;
	}
	head=smem_load_index(pipe->head,__ATOMIC_ACQUIRE);
	tail=smem_load_index(pipe->tail,__ATOMIC_RELAXED);
	if(head>=native->length||tail>=native->length||(head%GLINK_SMEM_ALIGNMENT)||(tail%GLINK_SMEM_ALIGNMENT)){
		dev_warn(&pipe->edge->dev,"invalid GLINK RX FIFO indices %#x/%#x",head,tail);
		return 0;
	}
	return head<tail?native->length-tail+head:head-tail;
}

static void smem_rx_peek(qcom_glink_pipe*native,void*data,unsigned offset,size_t count){
	glink_smem_pipe*pipe=container_of(native,glink_smem_pipe,native);
	size_t first;
	uint32_t tail;
	if(unlikely(!data||!smem_pipe_valid(pipe)||offset>=native->length||count>native->length)){
		if(data&&count)memzero(data,count);
		return;
	}
	tail=smem_load_index(pipe->tail,__ATOMIC_RELAXED);
	if(tail>=native->length){
		memzero(data,count);
		return;
	}
	tail=(uint32_t)((tail+offset)%native->length);
	first=MIN(count,native->length-tail);
	if(first)memcpy(data,pipe->fifo+tail,first);
	if(first<count)memcpy((uint8_t*)data+first,pipe->fifo,count-first);
}

static void smem_rx_advance(qcom_glink_pipe*native,size_t count){
	glink_smem_pipe*pipe=container_of(native,glink_smem_pipe,native);
	uint32_t tail;
	if(unlikely(!smem_pipe_valid(pipe)||count>native->length))return;
	tail=smem_load_index(pipe->tail,__ATOMIC_RELAXED);
	if(tail>=native->length)return;
	tail=(uint32_t)((tail+count)%native->length);
	smem_store_index(pipe->tail,tail,__ATOMIC_RELEASE);
}

static size_t smem_tx_space(glink_smem_pipe*pipe){
	uint32_t head,tail;
	if(unlikely(!smem_pipe_valid(pipe)))return 0;
	head=smem_load_index(pipe->head,__ATOMIC_RELAXED);
	tail=smem_load_index(pipe->tail,__ATOMIC_ACQUIRE);
	if(!smem_tx_indices_valid(pipe,head,tail))return 0;
	return tail<=head?pipe->native.length-head+tail:tail-head;
}

static size_t smem_tx_avail(qcom_glink_pipe*native){
	size_t available=smem_tx_space(container_of(native,glink_smem_pipe,native));
	if(available<GLINK_SMEM_FULL_RESERVE+GLINK_SMEM_BLOCKED_RESERVE)return 0;
	return available-GLINK_SMEM_FULL_RESERVE-GLINK_SMEM_BLOCKED_RESERVE;
}

static uint32_t smem_tx_write_one(glink_smem_pipe*pipe,uint32_t head,const void*data,size_t count){
	size_t first=MIN(count,pipe->native.length-head);
	if(first)memcpy(pipe->fifo+head,data,first);
	if(first<count)memcpy(pipe->fifo,(const uint8_t*)data+first,count-first);
	return (uint32_t)((head+count)%pipe->native.length);
}

static void smem_tx_write(qcom_glink_pipe*native,const void*header,size_t header_length,const void*data,size_t data_length){
	glink_smem_pipe*pipe=container_of(native,glink_smem_pipe,native);
	static const uint8_t padding[GLINK_SMEM_ALIGNMENT];
	size_t total,padded;
	uint32_t head;
	if(unlikely(!smem_pipe_valid(pipe)||(!header&&header_length)||(!data&&data_length)||header_length>SIZE_MAX-data_length))return;
	total=header_length+data_length;
	if(total>SIZE_MAX-(GLINK_SMEM_ALIGNMENT-1U))return;
	padded=round_up(total,GLINK_SMEM_ALIGNMENT);
	if(padded>native->length)return;
	head=smem_load_index(pipe->head,__ATOMIC_RELAXED);
	if(!smem_tx_indices_valid(
		pipe,head,smem_load_index(pipe->tail,__ATOMIC_ACQUIRE)
	))return;
	head=smem_tx_write_one(pipe,head,header,header_length);
	head=smem_tx_write_one(pipe,head,data,data_length);
	if(padded>total)head=smem_tx_write_one(pipe,head,padding,padded-total);
	smem_store_index(pipe->head,head,__ATOMIC_RELEASE);
}

/* Goes into the room smem_tx_avail() holds back, to have the remote report when it has read. */
static int smem_tx_write_notify(qcom_glink_pipe*native){
	glink_message message={.command=glink_cpu_to_le16(GLINK_CMD_READ_NOTIF)};
	static_assert(sizeof(message)<=GLINK_SMEM_BLOCKED_RESERVE,"READ_NOTIF fits the blocked reserve");
	if(smem_tx_space(container_of(native,glink_smem_pipe,native))<GLINK_SMEM_FULL_RESERVE+sizeof(message))return ENOSPC;
	smem_tx_write(native,&message,sizeof(message),NULL,0);
	return 0;
}

static void smem_tx_kick(qcom_glink_pipe*native){
	glink_smem_pipe*pipe=container_of(native,glink_smem_pipe,native);
	int r;
	if(pipe->edge->direct_kick){
		mem_barrier();
		mmio_write32(pipe->edge->irq_reg,pipe->edge->irq_mask);
		return;
	}
	r=mbox_send_message(pipe->edge->mbox,NULL,0);
	if(r<0)dev_warn(&pipe->edge->dev,"failed to kick GLINK mailbox: %s",strerror(-r));
}

void qcom_glink_smem_tx_init(glink_smem_pipe*pipe,qcom_glink_smem*edge,uint8_t*fifo,size_t length){
	pipe->fifo=fifo,pipe->edge=edge;
	pipe->native=(qcom_glink_pipe){
		.length=length,
		.avail=smem_tx_avail,
		.write=smem_tx_write,
		.write_notify=smem_tx_write_notify,
		.kick=smem_tx_kick,
	};
}

static int smem_rx_worker(void*argument){
	qcom_glink_smem*edge=argument;
	for(;;){
		int r;
		do{
			r=wait_for_completion_handoff(&edge->rx_event);
		}while(r==EINTR);
		if(r)return r;
		if(__atomic_load_n(&edge->stopping,__ATOMIC_ACQUIRE))break;
		qcom_glink_native_rx(edge->glink);
		__atomic_store_n(&edge->irq_pending,false,__ATOMIC_RELEASE);
		if(edge->irq_registered&&!__atomic_load_n(&edge->stopping,__ATOMIC_ACQUIRE))irq_enable(edge->irq);
	}
	return 0;
}

static int smem_start_rx_worker(qcom_glink_smem*edge){
	task*worker;
	int r;
	if(edge->rx_worker)return 0;
	__atomic_store_n(&edge->irq_pending,false,__ATOMIC_RELEASE);
	__atomic_store_n(&edge->stopping,false,__ATOMIC_RELEASE);
	worker=task_create_kernel_ex("qcom-glink-rx",smem_rx_worker,edge,TASK_PRIORITY_HIGHEST,false);
	if(!worker)return errno?:ENOMEM;
	edge->rx_worker=worker;
	if((r=task_start(worker))!=0){
		edge->rx_worker=NULL;
		task_free(worker);
		return r;
	}
	return 0;
}

static int smem_stop_rx_worker(qcom_glink_smem*edge){
	task*worker=edge->rx_worker;
	int r;
	if(!worker)return 0;
	__atomic_store_n(&edge->stopping,true,__ATOMIC_RELEASE);
	complete_all(&edge->rx_event);
	do{
		r=task_join(worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	edge->rx_worker=NULL;
	__atomic_store_n(&edge->irq_pending,false,__ATOMIC_RELEASE);
	return 0;
}

static bool smem_irq(unsigned irq,void*argument){
	qcom_glink_smem*edge=argument;
	if(unlikely(!edge||__atomic_load_n(&edge->stopping,__ATOMIC_ACQUIRE)||!edge->glink))return false;
	if(!__atomic_exchange_n(&edge->irq_pending,true,__ATOMIC_ACQ_REL)){
		irq_disable(irq);
		complete(&edge->rx_event);
	}
	return true;
}

static void smem_edge_name(qcom_glink_smem*edge){
	fdt tree=of_node_get_fdt(&edge->node);
	const char*name=NULL;
	int length=0;
	if(tree){
		name=fdt_getprop(tree,edge->node.node,"label",&length);
		if(!name||length<=0||!memchr(name,0,(size_t)length))
			name=fdt_get_name(tree,edge->node.node,NULL);
	}
	strlcpy(edge->dev.id,name&&name[0]?name:"qcom-glink-smem",sizeof(edge->dev.id));
}

static int smem_cleanup(qcom_glink_smem*edge){
	int r;
	if(!edge)return EINVAL;
	__atomic_store_n(&edge->stopping,true,__ATOMIC_RELEASE);
	if(edge->irq_registered){
		irq_disable(edge->irq);
		(void)irq_unregister_handler(edge->irq,smem_irq,edge);
		edge->irq_registered=false;
	}
	if((r=smem_stop_rx_worker(edge))!=0)return r;
	if(edge->glink){
		if((r=qcom_glink_native_remove(edge->glink))!=0)return r;
		edge->glink=NULL;
	}
	if(edge->mbox){
		mbox_free_channel(edge->mbox);
		edge->mbox=NULL;
	}
	if(edge->irq_reg){
		vfree(edge->irq_mapping);
		edge->irq_reg=NULL;
		edge->irq_mapping=NULL;
	}
	free(edge->rx);
	free(edge->tx);
	free(edge);
	return 0;
}

static int smem_init_direct_kick(qcom_glink_smem*edge){
	fdt tree;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t physical=0,length=0;
	uintn_t aligned,offset;
	size_t map_length;
	int index,r,property_length;
	if(!edge||!(tree=of_node_get_fdt(&edge->node)))return EINVAL;
	if(!fdt_getprop(
		tree,edge->node.node,"qcom,irq-mask",&property_length
	))return ENOENT;
	if(fdt_getprop_u32(
		tree,edge->node.node,"qcom,irq-mask",0,&edge->irq_mask
	)!=0)return EINVAL;
	if(!edge->irq_mask)return EINVAL;
	index=fdt_stringlist_search(
		tree,edge->node.node,"reg-names","irq-reg-base"
	);
	if(index<0)return ENOENT;
	if((r=of_address_to_resource(
		&edge->node,index,&physical,&length
	))!=0)return r;
	if(!length||physical>UINTN_MAX||length>SIZE_MAX||
		length-1U>UINTN_MAX-(uintn_t)physical)return ERANGE;
	aligned=round_down((uintn_t)physical,PAGE_SIZE);
	offset=(uintn_t)physical-aligned;
	if(offset>SIZE_MAX-length)return ERANGE;
	map_length=round_up((size_t)offset+(size_t)length,PAGE_SIZE);
	edge->irq_mapping=vmap_phys(aligned,map_length,MEM_MMIO,flags);
	if(!edge->irq_mapping)return errno?:ENOMEM;
	edge->irq_reg=(uint8_t*)edge->irq_mapping+offset;
	edge->direct_kick=true;
	return 0;
}

static qcom_glink_smem*qcom_glink_smem_register_internal(
	device*parent,of_node*node,uint32_t remote_pid,bool explicit_pid
){
	qcom_glink_smem*edge;
	volatile uint32_t*descriptor;
	void*tx_fifo;
	size_t size=0;
	int r;
	if(unlikely(!parent||!node||!of_node_get_fdt(node))){
		SETERR(EINVAL);
		return NULL;
	}
	if(!(edge=zalloc(sizeof(*edge))))return NULL;
	edge->node=*node;
	edge->dev.of=*node,edge->dev.parent=parent,edge->dev.status=DEVICE_STARTED;
	spinlock_init(&edge->dev.lock),spinlock_init(&edge->dev.tx_lock);
	completion_init(&edge->rx_event,"qcom-glink-rx");
	smem_edge_name(edge);
	if(explicit_pid)edge->remote_pid=remote_pid;
	else if((r=of_read_u32(
		&edge->node,"qcom,remote-pid",&edge->remote_pid
	))!=0)goto fail;
	if(!edge->remote_pid){
		r=EINVAL;
		goto fail;
	}
	edge->rx=zalloc(sizeof(*edge->rx));
	edge->tx=zalloc(sizeof(*edge->tx));
	if(!edge->rx||!edge->tx){
		r=ENOMEM;
		goto fail;
	}
	r=qcom_smem_alloc(edge->remote_pid,GLINK_SMEM_DESCRIPTOR_ITEM,GLINK_SMEM_DESCRIPTOR_SIZE);
	if(r&&r!=EEXIST)goto fail;
	descriptor=qcom_smem_get(edge->remote_pid,GLINK_SMEM_DESCRIPTOR_ITEM,&size);
	if(!descriptor){
		r=errno?:ENXIO;
		goto fail;
	}
	if(size!=GLINK_SMEM_DESCRIPTOR_SIZE){
		r=EINVAL;
		goto fail;
	}
	edge->tx->tail=&descriptor[0],edge->tx->head=&descriptor[1];
	edge->rx->tail=&descriptor[2],edge->rx->head=&descriptor[3];
	r=qcom_smem_alloc(edge->remote_pid,GLINK_SMEM_TX_FIFO_ITEM,GLINK_SMEM_FIFO_SIZE);
	if(r&&r!=EEXIST)goto fail;
	tx_fifo=qcom_smem_get(edge->remote_pid,GLINK_SMEM_TX_FIFO_ITEM,&size);
	if(!tx_fifo){
		r=errno?:ENXIO;
		goto fail;
	}
	if(size!=GLINK_SMEM_FIFO_SIZE){
		r=EINVAL;
		goto fail;
	}
	qcom_glink_smem_tx_init(edge->tx,edge,tx_fifo,size);
	edge->rx->edge=edge;
	edge->rx->native=(qcom_glink_pipe){
		.avail=smem_rx_avail,
		.peek=smem_rx_peek,
		.advance=smem_rx_advance,
	};
	if((r=of_irq_get(&edge->node,0,&edge->irq,&edge->irq_type))!=0)goto fail;
	if((r=irq_register(edge->irq,smem_irq,edge,edge->dev.id))!=0)goto fail;
	edge->irq_registered=true;
	if(edge->irq_type!=IRQ_TYPE_NONE)(void)irq_set_type(edge->irq,edge->irq_type);
	r=smem_init_direct_kick(edge);
	if(r==ENOENT){
		edge->mbox_client=(mbox_client){.dev=&edge->dev,.name=edge->dev.id};
		edge->mbox=mbox_request_channel_by_index(
			&edge->dev,&edge->mbox_client,0
		);
		if(!edge->mbox){
			r=EPROBE_DEFER;
			goto fail;
		}
	}else if(r!=0)goto fail;
	if(!edge->direct_kick&&!edge->mbox){
		r=EPROBE_DEFER;
		goto fail;
	}
	smem_store_index(edge->rx->tail,0,__ATOMIC_RELEASE);
	smem_store_index(edge->tx->head,0,__ATOMIC_RELEASE);
	edge->glink=qcom_glink_native_probe(&edge->dev,&edge->node,GLINK_FEATURE_INTENT_REUSE,&edge->rx->native,&edge->tx->native,false);
	if(!edge->glink){
		r=errno?:EIO;
		goto fail;
	}
	if((r=smem_start_rx_worker(edge))!=0)goto fail;
	irq_enable(edge->irq);
	dev_info(&edge->dev,"registered GLINK SMEM edge for remote PID %u",edge->remote_pid);
	return edge;
fail:
	(void)smem_cleanup(edge);
	SETERR(r);
	return NULL;
}

qcom_glink_smem*qcom_glink_smem_register(device*parent,of_node*node){
	return qcom_glink_smem_register_internal(parent,node,0,false);
}

qcom_glink_smem*qcom_glink_smem_register_for_remote(
	device*parent,of_node*node,uint32_t remote_pid
){
	if(!remote_pid){
		SETERR(EINVAL);
		return NULL;
	}
	return qcom_glink_smem_register_internal(parent,node,remote_pid,true);
}

/*
 * Once the remote has stopped, both sides' FIFO indices are stale. Clearing
 * all of them leaves a link that never carried data for whoever boots it next.
 */
int qcom_glink_smem_reset(uint32_t remote_pid){
	volatile uint32_t*descriptor;
	size_t size=0;
	if(unlikely(!remote_pid))return EINVAL;
	descriptor=qcom_smem_get(remote_pid,GLINK_SMEM_DESCRIPTOR_ITEM,&size);
	if(!descriptor)return errno==ENOENT?0:(errno?:ENXIO);
	if(size!=GLINK_SMEM_DESCRIPTOR_SIZE)return EINVAL;
	for(size_t i=0;i<size/sizeof(*descriptor);i++)smem_store_index(&descriptor[i],0,__ATOMIC_RELEASE);
	return 0;
}

int qcom_glink_smem_unregister(qcom_glink_smem*edge){
	int r;
	if(unlikely(!edge))return EINVAL;
	__atomic_store_n(&edge->stopping,true,__ATOMIC_RELEASE);
	if(edge->irq_registered){
		irq_disable(edge->irq);
		if((r=irq_unregister_handler(edge->irq,smem_irq,edge))!=0&&r!=ENOENT){
			__atomic_store_n(&edge->stopping,false,__ATOMIC_RELEASE);
			irq_enable(edge->irq);
			return r;
		}
		edge->irq_registered=false;
	}
	if((r=smem_stop_rx_worker(edge))!=0)return r;
	if(edge->glink){
		if((r=qcom_glink_native_remove(edge->glink))!=0)return r;
		edge->glink=NULL;
	}
	if(edge->mbox){
		mbox_free_channel(edge->mbox);
		edge->mbox=NULL;
	}
	if(edge->irq_reg){
		vfree(edge->irq_mapping);
		edge->irq_reg=NULL;
		edge->irq_mapping=NULL;
	}
	free(edge->rx),free(edge->tx),free(edge);
	return 0;
}
