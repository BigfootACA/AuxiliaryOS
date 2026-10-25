/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "qcom-gpi.h"

static void gpi_complete_event(gpi_channel*channel,unsigned new_read,uint32_t transferred,uint8_t code){
	gpi_desc*done=NULL;
	gpi_desc*done_tail=NULL;
	gpi_desc*desc;
	gpi_desc*pending=NULL;
	unsigned consumed,outstanding;
	uintn_t flags=spinlock_lock_irqsave(&channel->lock);
	consumed=gpi_ring_distance(&channel->ring,channel->ring.read,new_read);
	outstanding=gpi_ring_distance(&channel->ring,channel->ring.read,channel->ring.write);
	if(consumed>outstanding){
		dev_error(
			channel->instance->gpi->dev,
			"GPI%u channel %u completion advanced %u/%u TREs",
			channel->instance->id,
			channel->chid,
			consumed,
			outstanding
		);
		code=GPI_COMPLETION_ERROR;
		new_read=channel->ring.write;
	}
	if(code==GPI_COMPLETION_ERROR){
		done=channel->active_head;
		done_tail=channel->active_tail;
		pending=channel->pending_head;
		channel->active_head=channel->active_tail=NULL;
		channel->pending_head=channel->pending_tail=NULL;
		for(desc=done;desc;desc=desc->next){
			if(!channel->error_first)channel->error_first=desc->tx.cookie;
			channel->error_last=desc->tx.cookie;
		}
		for(desc=pending;desc;desc=desc->next){
			if(!channel->error_first)channel->error_first=desc->tx.cookie;
			channel->error_last=desc->tx.cookie;
		}
		if(done_tail)done_tail->next=pending;
		else done=pending;
		channel->failed=true;
		goto update;
	}
	while((desc=channel->active_head)&&consumed){
		unsigned needed=desc->tre_count-desc->consumed_tres;
		unsigned take=MIN(consumed,needed);
		desc->consumed_tres+=take,consumed-=take;
		if(desc->consumed_tres<desc->tre_count)break;
		(void)gpi_desc_pop(&channel->active_head,&channel->active_tail);
		channel->completed_cookie=desc->tx.cookie;
		gpi_desc_append(&done,&done_tail,desc);
	}
	update:
	channel->ring.read=new_read;
	(void)transferred;
	if(!channel->failed)gpi_issue_locked(channel);
	spinlock_unlock_irqrestore(&channel->lock,flags);
	gpi_desc_retire(channel,done);
}

static void gpi_process_events(gpi_instance*instance){
	gpi_device*gpi=instance->gpi;
	gpi_ring*ring=&instance->event_ring;
	unsigned hardware;
	if(!ring->configured)return;
	dma_sync_single_for_cpu(gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
	for(;;){
		uint32_t low=gpi_read(gpi,GPI_EV_CONTEXT(instance->id)+GPI_CONTEXT_RP_LSB);
		if(gpi_ring_index_from_low(ring,low,&hardware)!=0){
			dev_error(gpi->dev,"GPI%u invalid event RP %#x",instance->id,low);
			break;
		}
		if(hardware==ring->read)break;
		while(ring->read!=hardware){
			uint32_t*raw=(uint32_t*)(ring->base+(size_t)ring->read*GPI_ELEMENT_SIZE);
			uint32_t word2=gpi_le32(raw[2]),word3=gpi_le32(raw[3]);
			uint8_t type=(uint8_t)(word3>>16),chid=(uint8_t)(word3>>24);
			if(chid<GPI_CHANNELS_PER_INSTANCE&&(type==GPI_EVENT_XFER_COMPLETE||type==GPI_EVENT_IMMEDIATE)){
				gpi_channel*channel=&instance->channels[chid];
				unsigned tre_index;
				int valid;
				if(type==GPI_EVENT_XFER_COMPLETE)
					valid=gpi_ring_index_from_low(&channel->ring,gpi_le32(raw[0]),&tre_index);
				else{
					tre_index=(word2>>8)&0xffffU;
					valid=tre_index<channel->ring.elements?0:EINVAL;
				}
				if(!valid)gpi_complete_event(
					channel,
					(tre_index+1U)&(channel->ring.elements-1U),
					type==GPI_EVENT_IMMEDIATE?word2&0xfU:word2&0xffffffU,
					(uint8_t)(word2>>24)
				);
				else dev_error(gpi->dev,"GPI%u channel %u bad event TRE",instance->id,chid);
			}else if(type!=GPI_EVENT_STALE&&type!=GPI_EVENT_QUP_NOTIFY)
				dev_warn(gpi->dev,"GPI%u unknown event type %#x",instance->id,type);
			ring->read=(ring->read+1U)&(ring->elements-1U);
			ring->write=(ring->write+1U)&(ring->elements-1U);
		}
		mem_barrier();
		gpi_write(gpi,GPI_EV_DOORBELL(instance->id),gpi_ring_dma_low(ring,ring->write));
		gpi_write(gpi,GPI_IEOB_IRQ_CLEAR(instance->id),BIT(0));
	}
	dma_sync_single_for_device(gpi->dev,ring->dma,ring->length,DMA_FROM_DEVICE);
}

static void gpi_fail_instance(gpi_instance*instance){
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
		gpi_purge_channel(&instance->channels[i],true);
	instance->state=GPI_SW_TERMINATING;
}

bool gpi_irq(unsigned irq,void*arg){
	gpi_instance*instance=arg;
	gpi_device*gpi;
	uint32_t type;
	bool handled=false;
	(void)irq;
	if(!instance)return false;
	gpi=instance->gpi;
	if(!gpi||instance->state<GPI_SW_PREPARE)return false;
	for(unsigned loops=0;loops<32U;loops++){
		type=gpi_read(gpi,GPI_IRQ_TYPE(instance->id));
		if(!type){
			/* Before the scheduler runs, commands poll; their interrupt arrives once IRQs open. */
			if(!loops&&__atomic_exchange_n(&instance->irq_consumed,false,__ATOMIC_ACQ_REL))handled=true;
			break;
		}
		if(type&GPI_IRQ_GLOBAL){
			uint32_t status=gpi_read(gpi,GPI_GLOBAL_IRQ_STATUS(instance->id));
			gpi_write(gpi,GPI_GLOBAL_IRQ_CLEAR(instance->id),status);
			gpi_write(gpi,GPI_ERROR_LOG(instance->id),0);
			dev_error(gpi->dev,"GPI%u global error %#x",instance->id,status);
			gpi_fail_instance(instance);
			handled=true;
		}
		if(type&GPI_IRQ_GENERAL){
			uint32_t status=gpi_read(gpi,GPI_GENERAL_IRQ_STATUS(instance->id));
			gpi_write(gpi,GPI_GENERAL_IRQ_CLEAR(instance->id),status);
			if(status){
				dev_error(gpi->dev,"GPI%u error %#x",instance->id,status);
				gpi_fail_instance(instance);
			}
			handled=true;
		}
		if(type&GPI_IRQ_EV_CTRL){
			uint32_t source=gpi_read(gpi,GPI_EV_IRQ_SOURCE(instance->id));
			gpi_write(gpi,GPI_EV_IRQ_CLEAR(instance->id),source);
			instance->event_state=gpi_event_hw_state(instance);
			if(instance->command_waiting&&instance->command_is_event&&(source&BIT(0))){
				if(instance->command_opcode==GPI_EV_CMD_DEALLOCATE)
					instance->event_state=GPI_STATE_NOT_ALLOCATED;
				if(instance->command_opcode==GPI_EV_CMD_DEALLOCATE||instance->event_state==instance->command_expected){
					instance->command_observed=true;
					complete(&instance->command_completion);
				}
			}
			handled=true;
		}
		if(type&GPI_IRQ_CH_CTRL){
			uint32_t source=gpi_read(gpi,GPI_CH_IRQ_SOURCE(instance->id));
			gpi_write(gpi,GPI_CH_IRQ_CLEAR(instance->id),source);
			for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)if(source&BIT(i)){
				instance->channel_state[i]=gpi_channel_hw_state(instance,i);
				if(instance->command_waiting&&!instance->command_is_event&&instance->command_chid==i){
					if(instance->command_opcode==GPI_CH_CMD_DEALLOCATE)
						instance->channel_state[i]=GPI_STATE_NOT_ALLOCATED;
					if(instance->command_ignore||instance->command_opcode==GPI_CH_CMD_DEALLOCATE||instance->channel_state[i]==instance->command_expected){
						instance->command_observed=true;
						complete(&instance->command_completion);
					}
				}
			}
			handled=true;
		}
		if(type&GPI_IRQ_IEOB){
			gpi_write(gpi,GPI_IEOB_IRQ_CLEAR(instance->id),BIT(0));
			gpi_process_events(instance);
			handled=true;
		}
		if(type&~GPI_IRQ_ALL){
			dev_warn(gpi->dev,"GPI%u unhandled IRQ type %#x",instance->id,(unsigned)(type&~(uint32_t)GPI_IRQ_ALL));
			break;
		}
	}
	/* Serviced causes include any a poll left behind; nothing stays owed. */
	if(handled)__atomic_store_n(&instance->irq_consumed,false,__ATOMIC_RELEASE);
	return handled;
}

static int gpi_find_instance(gpi_device*gpi,uint32_t seid){
	for(unsigned i=0;i<gpi->max_instances;i++)if(gpi->instances[i].enabled){
		gpi_instance*instance=&gpi->instances[i];
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++)
			if(instance->channels[chid].chan->allocated&&instance->channels[chid].seid==seid)return (int)i;
	}
	for(unsigned i=0;i<gpi->max_instances;i++)if(gpi->instances[i].enabled){
		gpi_instance*instance=&gpi->instances[i];
		if(!instance->channels[0].chan->allocated&&!instance->channels[1].chan->allocated)return (int)i;
	}
	return -1;
}

static dma_chan*gpi_xlate(dma_device*engine,const uint32_t*args,unsigned count){
	gpi_device*gpi=container_of(engine,gpi_device,engine);
	uint32_t chid,seid,protocol;
	int found;
	/*
	 * Downstream adds a ring size and an event priority. The rings here have
	 * a fixed size, as in Linux, and the priority only chose whether events
	 * complete in the interrupt; here they always complete outside it.
	 */
	if(gpi->downstream){
		if(count!=5U||!args[3]||gpi->event_factor>=32U||GPI_TRANSFER_ELEMENTS>(GPI_EVENT_ELEMENTS>>gpi->event_factor))
			return NULL;
	}else if(count!=3U)return NULL;
	chid=args[0];
	seid=args[1];
	protocol=args[2];
	if((chid>=GPI_CHANNELS_PER_INSTANCE&&chid!=UINT32_MAX)||seid>7U||protocol<QCOM_GPI_SPI||protocol>QCOM_GPI_I2C)return NULL;
	if((found=gpi_find_instance(gpi,seid))<0)return NULL;
	if(chid==UINT32_MAX){
		chid=!gpi->instances[found].channels[0].chan->allocated?0U:1U;
		if(gpi->instances[found].channels[chid].chan->allocated)return NULL;
	}
	{
		gpi_channel*channel=&gpi->instances[found].channels[chid];
		if(channel->chan->allocated)return NULL;
		channel->seid=seid;
		channel->protocol=protocol;
		return channel->chan;
	}
}

static const dma_device_ops gpi_ops={
	.alloc_chan_resources=gpi_alloc_chan,
	.free_chan_resources=gpi_free_chan,
	.config=gpi_config,
	.prep_slave_sg=gpi_prep_slave_sg,
	.free_descriptor=gpi_free_descriptor,
	.tx_submit=gpi_submit,
	.issue_pending=gpi_issue_pending,
	.terminate_all=gpi_terminate,
	.pause=gpi_pause,
	.resume=gpi_resume,
	.tx_status=gpi_tx_status,
};

/*
 * Return every channel and event ring to not-allocated, as Linux frees them,
 * so the engine holds no ring of ours and the next OS finds it unclaimed.
 * Interrupts may no longer arrive here, so with the line off each command
 * completes by polling the channel state.
 */
static int gpi_handoff_stop(device*dev){
	gpi_device*gpi=dev?dev->data:NULL;
	int error=0;
	if(!gpi||!gpi->instances)return 0;
	for(unsigned i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		int r;
		if(!instance->enabled)continue;
		if(instance->irq_line_enabled){
			irq_disable(instance->irq);
			instance->irq_line_enabled=false;
		}
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
			gpi_channel*channel=&instance->channels[chid];
			if(instance->channel_state[chid]==GPI_STATE_NOT_ALLOCATED)continue;
			r=0;
			if(instance->channel_state[chid]==GPI_STATE_STARTED)
				r=gpi_channel_command(instance,channel,GPI_CH_CMD_STOP,GPI_STATE_STOPPED,false);
			if(!r)r=gpi_channel_command(instance,channel,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false);
			if(!r)r=gpi_channel_command(instance,channel,GPI_CH_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED,false);
			if(r&&!error)error=r;
		}
		if(instance->event_state!=GPI_STATE_NOT_ALLOCATED){
			r=gpi_event_command(instance,GPI_EV_CMD_DEALLOCATE,GPI_STATE_NOT_ALLOCATED);
			if(r&&!error)error=r;
		}
		gpi_disable_interrupts(instance);
	}
	return error;
}

static void gpi_release(gpi_device*gpi){
	if(!gpi)return;
	if(gpi->dma_handoff_registered&&!device_dma_handoff_unregister(&gpi->handoff))
		gpi->dma_handoff_registered=false;
	if(gpi->engine.registered)(void)dma_unregister_device(&gpi->engine);
	if(gpi->instances)for(unsigned i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		if(!instance->enabled)continue;
		gpi_disable_interrupts(instance);
		if(instance->irq_registered){
			if(instance->irq_line_enabled)irq_disable(instance->irq);
			instance->irq_line_enabled=false;
			(void)irq_unregister_handler(instance->irq,gpi_irq,instance);
			instance->irq_registered=false;
		}
		gpi_ring_free(gpi,&instance->event_ring);
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
			gpi_purge_channel(&instance->channels[chid],false);
			gpi_ring_free(gpi,&instance->channels[chid].ring);
			free(instance->channels[chid].peripheral_config);
		}
	}
	free(gpi->engine.channels);
	gpi->engine.channels=NULL;
	free(gpi->instances);
	gpi->instances=NULL;
}

static int gpi_read_u32_property(of_node*node,const char*name,uint32_t*value){
	int r=of_read_u32(node,name,value);
	if(!r)return 0;
	return r==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
}

static int gpi_read_topology(gpi_device*gpi,const gpi_variant*variant){
	const char*count_name=variant->downstream?"qcom,max-num-gpii":"dma-channels";
	const char*mask_name=variant->downstream?"qcom,gpii-mask":"dma-channel-mask";
	uint32_t value;
	int r;
	if((r=gpi_read_u32_property(&gpi->dev->of,count_name,&value))!=0)return r;
	gpi->max_instances=value;
	if(!gpi->max_instances||gpi->max_instances>GPI_MAX_INSTANCES)return E2BIG;
	if((r=gpi_read_u32_property(&gpi->dev->of,mask_name,&gpi->instance_mask))!=0)return r;
	if(!gpi->instance_mask||(gpi->instance_mask&~((uint32_t)BIT(gpi->max_instances)-1U)))return EINVAL;
	if(variant->downstream){
		/* The downstream binding names the per-SoC EE offset the compatible implies upstream. */
		if((r=gpi_read_u32_property(&gpi->dev->of,"qcom,gpi-ee-offset",&value))==0)gpi->ee_offset=value;
		else if(r!=ENOENT)return r;
		if((r=gpi_read_u32_property(&gpi->dev->of,"qcom,ev-factor",&value))!=0)return r;
		if(value>=32U||GPI_TRANSFER_ELEMENTS>(GPI_EVENT_ELEMENTS>>value))return E2BIG;
		gpi->event_factor=value;
	}
	return 0;
}

static int gpi_probe(device*dev){
	gpi_device*gpi;
	const gpi_variant*variant;
	unsigned public_at=0;
	int r;
	if(unlikely(!dev||(gpi=dev->data)==NULL||!dev->of.match||!dev->res||dev->res->length>SIZE_MAX))return EINVAL;
	variant=dev->of.match->data;
	if(unlikely(!variant))return EINVAL;
	memzero(gpi,sizeof(*gpi));
	gpi->dev=dev;
	gpi->base=(uint8_t*)(uintptr_t)dev->res->base;
	gpi->size=(size_t)dev->res->length;
	gpi->ee_offset=variant->ee_offset;
	gpi->downstream=variant->downstream;
	if((r=gpi_read_topology(gpi,variant))!=0)return r;
	for(unsigned i=0;i<gpi->max_instances;i++)
		if(gpi->instance_mask&BIT(i))gpi->public_channel_count+=2U;
	gpi->instances=zalloc((size_t)gpi->max_instances*sizeof(*gpi->instances));
	if(unlikely(!gpi->instances))return ENOMEM;
	gpi->engine.channels=zalloc((size_t)gpi->public_channel_count*sizeof(*gpi->engine.channels));
	if(unlikely(!gpi->engine.channels)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned i=0;i<gpi->max_instances;i++){
		gpi_instance*instance=&gpi->instances[i];
		irq_type type;
		if(!(gpi->instance_mask&BIT(i)))continue;
		if(!gpi_offset_valid(gpi,GPI_CH_SCRATCH(i,1,3))||!gpi_offset_valid(gpi,GPI_INSTANCE_SCRATCH1(i))){
			r=ERANGE;
			goto fail;
		}
		if(!gpi_offset_valid(gpi,GPI_ERROR_LOG(i))||!gpi_offset_valid(gpi,GPI_EV_DOORBELL(i)+4U)){
			r=ERANGE;
			goto fail;
		}
		instance->gpi=gpi;
		instance->id=i;
		instance->enabled=true;
		mutex_init(&instance->control_lock,"qcom-gpi-control");
		completion_init(&instance->command_completion,"qcom-gpi-command");
		for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
			gpi_channel*channel=&instance->channels[chid];
			dma_chan*core=&gpi->engine.channels[public_at++];
			channel->instance=instance;
			channel->chan=core;
			channel->chid=chid;
			spinlock_init(&channel->lock);
			INIT_WORK(&channel->retire_work,gpi_retire_work);
			core->dev=dev;
			core->name=chid?"gpi-rx":"gpi-tx";
			core->private=channel;
		}
		gpi_disable_interrupts(instance);
		if((r=of_irq_get(&dev->of,(int)i,&instance->irq,&type))!=0)goto fail;
		if((r=irq_register(instance->irq,gpi_irq,instance,"qcom-gpi-dma"))!=0)
			goto fail;
		instance->irq_registered=true;
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(instance->irq,type))!=0&&r!=ENOTSUP)goto fail;
		irq_enable(instance->irq);
		instance->irq_line_enabled=true;
	}
	gpi->engine=(dma_device){
		.name=dev->id,
		.dev=dev,
		.channels=gpi->engine.channels,
		.channel_count=gpi->public_channel_count,
		.ops=&gpi_ops,
		.of_xlate=gpi_xlate,
	};
	if((r=dma_register_device(&gpi->engine))!=0)goto fail;
	if((r=device_dma_handoff_register(&gpi->handoff,dev,gpi_handoff_stop))!=0)goto fail;
	gpi->dma_handoff_registered=true;
	dev_info(dev,"GPI DMA: %u GPII, mask %#x, EE offset %#x",gpi->max_instances,gpi->instance_mask,gpi->ee_offset);
	return 0;
	fail:
	gpi_release(gpi);
	return r;
}

static int gpi_remove(device*dev){
	gpi_device*gpi=dev?dev->data:NULL;
	int r;
	if(unlikely(!gpi))return EINVAL;
	if(gpi->dma_handoff_registered){
		if((r=device_dma_handoff_unregister(&gpi->handoff))!=0)return r;
		gpi->dma_handoff_registered=false;
	}
	if(gpi->engine.registered&&(r=dma_unregister_device(&gpi->engine))!=0)return r;
	gpi_release(gpi);
	return 0;
}

static const gpi_variant gpi_ee0={.ee_offset=0,.downstream=false};
static const gpi_variant gpi_ee10000={.ee_offset=0x10000U,.downstream=false};
static const gpi_variant gpi_downstream_ee0={.ee_offset=0,.downstream=true};

#endif
static const of_match gpi_of_match[]={
	OF_MATCH("qcom,gpi-dma",&gpi_downstream_ee0),
	OF_MATCH("qcom,sdm845-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm6350-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,glymur-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,kaanapali-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,milos-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qcm2290-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qcs8300-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qdu1000-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sa8775p-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sar2130p-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sc7280-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sc8280xp-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sdx75-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm6115-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm6375-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8350-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8450-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8150-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm8250-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm8550-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8650-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,sm8750-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,x1e80100-gpi-dma",&gpi_ee10000),
	OF_MATCH("qcom,qcs615-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sdm670-gpi-dma",&gpi_ee0),
	OF_MATCH("qcom,sm6125-gpi-dma",&gpi_ee0),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_gpi_acpi,gpi_of_match,false);
#else
extern const struct driver_acpi_ops qcom_gpi_acpi;

static driver gpi_driver={
	.acpi=&qcom_gpi_acpi,
	.id="qcom-gpi-dma",
	.name="Qualcomm GPI DMA Controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(gpi_device),
	.of=(of_match*)gpi_of_match,
	.probe=gpi_probe,
	.remove=gpi_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(gpi_driver);
#endif
