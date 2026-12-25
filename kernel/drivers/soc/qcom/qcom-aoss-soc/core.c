/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm AOSS side-channel QMP transport, adapted from Linux mainline. */

#define TAG "qcom-aoss-qmp"
#include"qcom-aoss-soc.h"
#include<kernel/soc/qcom/smem.h>

static uint32_t qmp_read(qmp*handle,unsigned offset){
	return mmio_read32(handle->msgram+handle->desc_offset+offset);
}

static void qmp_write(qmp*handle,unsigned offset,uint32_t value){
	mmio_write32(handle->msgram+handle->desc_offset+offset,value);
}

static uint32_t qmp_message_read(qmp*handle,unsigned offset){
	return mmio_read32(handle->msgram+offset);
}

static void qmp_message_write(qmp*handle,unsigned offset,uint32_t value){
	mmio_write32(handle->msgram+offset,value);
}

static bool qmp_magic_valid(qmp*handle){
	return qmp_read(handle,QMP_DESC_MAGIC)==QMP_MAGIC;
}

static bool qmp_link_acked(qmp*handle){
	return qmp_read(handle,QMP_DESC_MCORE_LINK_STATE_ACK)==QMP_STATE_UP;
}

static bool qmp_channel_acked(qmp*handle){
	return qmp_read(handle,QMP_DESC_MCORE_CH_STATE_ACK)==QMP_STATE_UP;
}

static bool qmp_remote_channel_up(qmp*handle){
	return qmp_read(handle,QMP_DESC_UCORE_CH_STATE)==QMP_STATE_UP;
}

static bool qmp_message_empty(qmp*handle){
	return qmp_message_read(handle,(unsigned)handle->offset)==0;
}

static int qmp_kick(qmp*handle){
	int r;
	if(handle->direct_kick){
		mem_barrier();
		mmio_write32(handle->irq_reg,handle->irq_mask);
		return 0;
	}
	r=mbox_send_message(handle->mbox_chan,NULL,0);
	return r<0?-r:0;
}

static int qmp_wait_condition(qmp*handle,qmp_condition condition){
	bool timed=timer_is_initialized();
	uint64_t start=timed?timer_read_milliseconds():0;
	unsigned spins=QMP_FALLBACK_SPINS;
	int r;
	while(!condition(handle)){
		if(timed){
			uint64_t elapsed=timer_read_milliseconds()-start;
			if(elapsed>=QMP_TIMEOUT_MS)return ETIMEDOUT;
			if(sched_is_enabled()){
				/* AOSS reads the message whatever happens to the sender: a signal must not end the wait. */
				r=wait_for_completion_uninterruptible_timeout(&handle->event,QMP_TIMEOUT_MS-elapsed);
				if(condition(handle))return 0;
				if(r&&r!=ETIMEDOUT)return r;
				if(r==ETIMEDOUT)return ETIMEDOUT;
				completion_reinit(&handle->event);
				continue;
			}
		}else if(!spins--)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static int qmp_kick_and_wait(qmp*handle,qmp_condition condition){
	int r;
	completion_reinit(&handle->event);
	if((r=qmp_kick(handle))!=0)return r;
	return qmp_wait_condition(handle,condition);
}

static void qmp_set_down(qmp*handle){
	qmp_write(handle,QMP_DESC_MCORE_CH_STATE,QMP_STATE_DOWN);
	qmp_write(handle,QMP_DESC_MCORE_LINK_STATE,QMP_STATE_DOWN);
	if(qmp_kick(handle)!=0)
		dev_warning(handle->dev,"failed to signal closed QMP channel");
}

static int qmp_open(qmp*handle){
	uint32_t offset,size,value,version;
	int r;
	if(!qmp_magic_valid(handle)){
		dev_error(handle->dev,"QMP magic does not match");
		return EINVAL;
	}
	version=qmp_read(handle,QMP_DESC_VERSION);
	if(version!=QMP_VERSION){
		dev_error(handle->dev,"unsupported QMP version %u",version);
		return ENOTSUP;
	}
	offset=qmp_read(handle,QMP_DESC_MCORE_MBOX_OFFSET);
	size=qmp_read(handle,QMP_DESC_MCORE_MBOX_SIZE);
	if(
		!size||size<sizeof(uint32_t)+QMP_MSG_LEN||(offset&3U)||offset>handle->msgram_size||
		sizeof(uint32_t)+QMP_MSG_LEN>handle->msgram_size-offset
	){
		dev_error(handle->dev,"invalid QMP mailbox offset %#x size %#x",offset,size);
		return ERANGE;
	}
	handle->offset=offset;
	handle->size=size;
	value=qmp_read(handle,QMP_DESC_UCORE_LINK_STATE);
	qmp_write(handle,QMP_DESC_UCORE_LINK_STATE_ACK,value);
	qmp_write(handle,QMP_DESC_MCORE_LINK_STATE,QMP_STATE_UP);
	if((r=qmp_kick_and_wait(handle,qmp_link_acked))!=0){
		dev_error(handle->dev,"AOSS did not acknowledge QMP link");
		goto fail_link;
	}
	qmp_write(handle,QMP_DESC_MCORE_CH_STATE,QMP_STATE_UP);
	if((r=qmp_kick_and_wait(handle,qmp_remote_channel_up))!=0){
		dev_error(handle->dev,"AOSS did not open QMP channel");
		goto fail_channel;
	}
	qmp_write(handle,QMP_DESC_UCORE_CH_STATE_ACK,QMP_STATE_UP);
	if((r=qmp_kick_and_wait(handle,qmp_channel_acked))!=0){
		dev_error(handle->dev,"AOSS did not acknowledge QMP channel");
		goto fail_channel;
	}
	return 0;
fail_channel:
	qmp_write(handle,QMP_DESC_MCORE_CH_STATE,QMP_STATE_DOWN);
fail_link:
	qmp_write(handle,QMP_DESC_MCORE_LINK_STATE,QMP_STATE_DOWN);
	(void)qmp_kick(handle);
	return r;
}

static bool qmp_irq(unsigned irq,void*arg){
	qmp*handle=arg;
	(void)irq;
	if(unlikely(!handle))return false;
	complete_all(&handle->event);
	return true;
}

static int qmp_begin_call(qmp*handle){
	uintn_t flags;
	if(unlikely(!handle))return EINVAL;
	flags=spinlock_lock_irqsave(&handle->state_lock);
	if(!handle->ready||handle->removing){
		spinlock_unlock_irqrestore(&handle->state_lock,flags);
		return ENODEV;
	}
	if(handle->active_calls==UINT_MAX){
		spinlock_unlock_irqrestore(&handle->state_lock,flags);
		return EOVERFLOW;
	}
	handle->active_calls++;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	return 0;
}

static void qmp_end_call(qmp*handle){
	uintn_t flags=spinlock_lock_irqsave(&handle->state_lock);
	if(handle->active_calls)handle->active_calls--;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
}

int qmp_send(qmp*handle,const char*fmt,...){
	char buffer[QMP_MSG_LEN];
	va_list args;
	int len,r;
	if(unlikely(!handle||!fmt))return EINVAL;
	memset(buffer,0,sizeof(buffer));
	va_start(args,fmt);
	len=vsnprintf(buffer,sizeof(buffer),fmt,args);
	va_end(args);
	if(len<0||(size_t)len>=sizeof(buffer))return E2BIG;
	if((r=mutex_lock(&handle->tx_lock))!=0)return r;
	if((r=qmp_begin_call(handle))!=0)goto out_unlock;
	for(unsigned i=0;i<QMP_MSG_LEN/sizeof(uint32_t);i++){
		uint32_t word;
		memcpy(&word,buffer+i*sizeof(word),sizeof(word));
		qmp_message_write(handle,(unsigned)(handle->offset+sizeof(uint32_t)+i*sizeof(uint32_t)),word);
	}
	qmp_message_write(handle,(unsigned)handle->offset,QMP_MSG_LEN);
	(void)qmp_message_read(handle,(unsigned)handle->offset);
	completion_reinit(&handle->event);
	if((r=qmp_kick(handle))==0)
		r=qmp_wait_condition(handle,qmp_message_empty);
	if(r){
		qmp_message_write(handle,(unsigned)handle->offset,0);
		(void)qmp_message_read(handle,(unsigned)handle->offset);
		dev_error(handle->dev,"AOSS did not acknowledge QMP message");
	}
	qmp_end_call(handle);
out_unlock:
	mutex_unlock(&handle->tx_lock);
	return r;
}

qmp*qmp_get(device*consumer){
	fdt tree;
	of_phandle_args args;
	device*provider;
	qmp*handle;
	uintn_t flags;
	int r;
	if(unlikely(!consumer))EPRET(EINVAL);
	tree=of_node_get_fdt(&consumer->of);
	if(unlikely(!tree))EPRET(ENODEV);
	if(fdt_getprop(tree,consumer->of.node,"qcom,qmp",NULL))
		r=of_parse_phandle_with_fixed_args(&consumer->of,"qcom,qmp",0,0,&args);
	else if(fdt_getprop(tree,consumer->of.node,"qcom,signal-aop",NULL))
		r=of_parse_phandle_with_args(&consumer->of,"mboxes","#mbox-cells",0,&args);
	else r=ENOENT;
	if(r)EPRET(r);
	provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider||provider->driver!=&qcom_aoss_driver||provider->status!=DEVICE_STARTED)EPRET(EPROBE_DEFER);
	if(unlikely(!(handle=provider->data)))EPRET(EPROBE_DEFER);
	if(handle->forward)handle=handle->forward;
	flags=spinlock_lock_irqsave(&handle->state_lock);
	if(!handle->ready||handle->removing){
		spinlock_unlock_irqrestore(&handle->state_lock,flags);
		EPRET(EPROBE_DEFER);
	}
	if(handle->users==UINT_MAX){
		spinlock_unlock_irqrestore(&handle->state_lock,flags);
		EPRET(EOVERFLOW);
	}
	handle->users++;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	errno=0;
	return handle;
}

void qmp_put(qmp*handle){
	uintn_t flags;
	if(!handle)return;
	flags=spinlock_lock_irqsave(&handle->state_lock);
	if(handle->users)handle->users--;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
}

static int qmp_qdss_prepare(clk_hw*hw){
	qmp*handle=hw?hw->private:NULL;
	return qmp_send(handle,"{class: clock, res: qdss, val: 1}");
}

static void qmp_qdss_unprepare(clk_hw*hw){
	qmp*handle=hw?hw->private:NULL;
	int r=qmp_send(handle,"{class: clock, res: qdss, val: 0}");
	if(r&&handle)dev_warning(handle->dev,"failed to disable QDSS clock: %s",strerror(r));
}

static const clk_ops qmp_qdss_ops={
	.prepare=qmp_qdss_prepare,
	.unprepare=qmp_qdss_unprepare,
};

int qmp_clock_register(qmp*handle){
	uint32_t cells;
	int n,r;
	if(handle->direct_kick)return 0;
	/* Only the AOSS edge provides the QDSS clock; other QMP edges are plain mailboxes. */
	if(of_read_u32(&handle->dev->of,"#clock-cells",&cells)!=0)return 0;
	if(cells!=0)return EINVAL;
	n=snprintf(handle->clock_name,sizeof(handle->clock_name),"%s::qdss",handle->dev->id);
	if(n<0||(size_t)n>=sizeof(handle->clock_name))return EOVERFLOW;
	handle->qdss_hw=(clk_hw){
		.name=handle->clock_name,
		.ops=&qmp_qdss_ops,
		.private=handle,
	};
	if((r=clk_hw_register(&handle->qdss_hw))!=0)return r;
	handle->qdss_registered=true;
	handle->clock_hws[0]=&handle->qdss_hw;
	handle->clock_provider=(clk_provider){
		.dev=handle->dev,
		.of_fdt=of_node_get_fdt(&handle->dev->of),
		.of_node=handle->dev->of.node,
		.clocks=handle->clock_hws,
		.num_clocks=ARRAY_SIZE(handle->clock_hws),
		.clock_cells=0,
		.of_node_valid=true,
	};
	if(!handle->clock_provider.of_fdt){
		r=ENODEV;
		goto fail;
	}
	if((r=clk_provider_register(&handle->clock_provider))!=0)goto fail;
	handle->clock_provider_registered=true;
	return 0;
fail:
	(void)clk_hw_unregister(&handle->qdss_hw);
	handle->qdss_registered=false;
	return r;
}

int qmp_clock_unregister(qmp*handle){
	int rollback,r;
	if(handle->clock_provider_registered){
		if((r=clk_provider_unregister(&handle->clock_provider))!=0)return r;
		handle->clock_provider_registered=false;
	}
	if(handle->qdss_registered){
		if((r=clk_hw_unregister(&handle->qdss_hw))!=0){
			rollback=clk_provider_register(&handle->clock_provider);
			if(!rollback)handle->clock_provider_registered=true;
			else dev_error(handle->dev,"failed to restore QDSS clock provider: %s",strerror(rollback));
			return r;
		}
		handle->qdss_registered=false;
	}
	return 0;
}

static int qmp_request_mailbox(qmp*handle){
	of_phandle_args args;
	device*provider;
	int count,r;
	count=of_count_phandle_with_args(&handle->dev->of,"mboxes","#mbox-cells");
	if(count!=1)return EINVAL;
	if((r=of_parse_phandle_with_args(&handle->dev->of,"mboxes","#mbox-cells",0,&args))!=0)return r;
	provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider||provider->status!=DEVICE_STARTED)return EPROBE_DEFER;
	handle->mbox_client=(mbox_client){
		.dev=handle->dev,
		.name="aoss-qmp",
		.tx_tout_ms=QMP_TIMEOUT_MS,
	};
	handle->mbox_chan=mbox_request_channel_by_index(handle->dev,&handle->mbox_client,0);
	return handle->mbox_chan?0:EBUSY;
}

static device_mem*qmp_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*qmp_named_resource(device*dev,const char*name,unsigned fallback){
	fdt tree;
	int index;
	if(unlikely(!dev||!name))return NULL;
	if(!(tree=of_node_get_fdt(&dev->of)))return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return qmp_nth_resource(dev,fallback);
	return qmp_nth_resource(dev,(unsigned)index);
}

static int qmp_init_legacy(qmp*handle){
	device_mem*msgram,*irq_reg;
	uint32_t offset=0;
	int r;
	msgram=qmp_named_resource(handle->dev,"msgram",0);
	irq_reg=qmp_named_resource(handle->dev,"irq-reg-base",1);
	if(!msgram||!irq_reg||msgram->length>SIZE_MAX||irq_reg->length<sizeof(uint32_t))return ENODEV;
	if(of_read_u32(&handle->dev->of,"mbox-desc-offset",&offset)!=0)offset=0;
	if(offset>msgram->length||QMP_DESC_SIZE>msgram->length-offset)return ERANGE;
	if((r=of_read_u32(&handle->dev->of,"qcom,irq-mask",&handle->irq_mask))!=0)return r;
	if(!handle->irq_mask)return EINVAL;
	handle->msgram=(uint8_t*)(uintptr_t)msgram->base;
	handle->msgram_size=(size_t)msgram->length;
	handle->desc_offset=offset;
	handle->irq_reg=(uint8_t*)(uintptr_t)irq_reg->base;
	handle->direct_kick=true;
	return 0;
}

static int qmp_init_smem(qmp*handle){
	uint32_t pid,offset=0;
	size_t size=0;
	void*ram;
	if(of_read_u32(&handle->dev->of,"qcom,remote-pid",&pid))return EINVAL;
	if(!qcom_smem_is_available())return EPROBE_DEFER;
	errno=0;
	/* The remote allocates the item while it boots, long before this processor. */
	if(!(ram=qcom_smem_get(pid,QMP_SMEM_ITEM,&size)))return errno==ENOENT?ENODEV:errno?:EPROBE_DEFER;
	if(of_read_u32(&handle->dev->of,"mbox-desc-offset",&offset))offset=0;
	if(size>SIZE_MAX||offset>size||QMP_DESC_SIZE>size-offset)return ERANGE;
	handle->msgram=ram;
	handle->msgram_size=size;
	handle->desc_offset=offset;
	return 0;
}

void qmp_probe_cleanup(qmp*handle){
	uintn_t flags;
	if(!handle)return;
	flags=spinlock_lock_irqsave(&handle->state_lock);
	handle->ready=false;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	(void)qmp_cooling_unregister(handle);
	if(handle->clock_provider_registered)
		(void)clk_provider_unregister(&handle->clock_provider);
	handle->clock_provider_registered=false;
	if(handle->qdss_registered)(void)clk_hw_unregister(&handle->qdss_hw);
	handle->qdss_registered=false;
	if(handle->opened)qmp_set_down(handle);
	handle->opened=false;
	if(handle->irq_registered){
		irq_disable(handle->irq);
		(void)irq_unregister_handler(handle->irq,qmp_irq,handle);
	}
	handle->irq_registered=false;
	if(handle->mbox_chan)mbox_free_channel(handle->mbox_chan);
	handle->mbox_chan=NULL;
}

int qmp_probe(device*dev){
	qmp*handle;
	fdt tree;
	uintn_t flags;
	bool legacy;
	int r;
	if(unlikely(!dev||!(handle=dev->data)))return EINVAL;
	handle->dev=dev;
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree))return ENODEV;
	legacy=fdt_node_check_compatible(tree,dev->of.node,"qcom,qmp-mbox")==0;
	if(legacy&&fdt_getprop(tree,dev->of.node,"qcom,qmp",NULL))
		return qmp_mailbox_probe(handle);
	if(!dev->res){
		/* As downstream msm_qmp: the remote's SMEM item is the message RAM, kicked through the mailbox. */
		if((r=qmp_init_smem(handle))!=0)return r;
		legacy=false;
	}else if(legacy){
		if((r=qmp_init_legacy(handle))!=0)return r;
	}else{
		if(dev->res->length>SIZE_MAX||dev->res->length<QMP_DESC_SIZE)return ERANGE;
		handle->msgram=(uint8_t*)(uintptr_t)dev->res->base;
		handle->msgram_size=(size_t)dev->res->length;
	}
	completion_init(&handle->event,"qcom-aoss-qmp-event");
	mutex_init(&handle->tx_lock,"qcom-aoss-qmp-tx");
	spinlock_init(&handle->state_lock);
	if(!legacy&&(r=qmp_request_mailbox(handle))!=0)return r;
	if((r=of_irq_get(&dev->of,0,&handle->irq,&handle->irq_type))!=0)goto fail;
	if((r=irq_register(handle->irq,qmp_irq,handle,"qcom-aoss-qmp"))!=0)goto fail;
	handle->irq_registered=true;
	if(handle->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(handle->irq,handle->irq_type))!=0)goto fail;
	irq_enable(handle->irq);
	if((r=qmp_open(handle))!=0)goto fail;
	handle->opened=true;
	if((r=qmp_clock_register(handle))!=0)goto fail;
	flags=spinlock_lock_irqsave(&handle->state_lock);
	handle->ready=true;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	if((r=qmp_cooling_register(handle))!=0)goto fail;
	dev_info(dev,"Qualcomm AOSS QMP v%u mailbox offset %#zx size %#zx%s",QMP_VERSION,handle->offset,handle->size,legacy?" (legacy direct kick)":"");
	return 0;
fail:
	qmp_probe_cleanup(handle);
	return r;
}
