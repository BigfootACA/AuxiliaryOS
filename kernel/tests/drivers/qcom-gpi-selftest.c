/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/soc/dma/qcom-gpi/qcom-gpi.h"
#include<kernel/tests/selftest.h>

typedef struct gpi_callback_test{
	completion done;
	gpi_instance*instance;
	bool unlocked,reentered;
	int terminate;
}gpi_callback_test;

typedef struct gpi_reset_test{
	work_struct work;
	completion ready;
	gpi_instance*instance;
	unsigned commands;
	bool serialized,stop;
}gpi_reset_test;

static void gpi_test_reset_work(work_struct*work){
	gpi_reset_test*test=container_of_work(work,gpi_reset_test,work);
	gpi_instance*instance=test->instance;
	uint32_t previous=UINT32_MAX;
	uint64_t deadline=timer_read_milliseconds()+2000U;
	complete(&test->ready);
	while(!__atomic_load_n(&test->stop,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline){
		uint32_t command=gpi_read(instance->gpi,GPI_CH_COMMAND(instance->id));
		if(instance->command_waiting&&!instance->command_is_event&&command!=previous&&
			command==((uint32_t)instance->command_opcode<<24|instance->command_chid)){
			uintn_t flags=spinlock_lock_irqsave(&instance->event_lock.lock);
			if(!instance->event_lock.held)
				__atomic_store_n(&test->serialized,false,__ATOMIC_RELAXED);
			spinlock_unlock_irqrestore(&instance->event_lock.lock,flags);
			unsigned chid=instance->command_chid;
			gpi_write(instance->gpi,GPI_CH_CONTEXT(instance->id,chid),
				(uint32_t)instance->command_expected<<20);
			instance->channel_state[chid]=instance->command_expected;
			instance->command_observed=true;
			previous=command;
			__atomic_add_fetch(&test->commands,1,__ATOMIC_RELAXED);
			complete(&instance->command_completion);
			if(__atomic_load_n(&test->commands,__ATOMIC_RELAXED)==3)break;
		}
		task_msleep(1);
	}
}

static void gpi_test_callback(void*arg){
	gpi_callback_test*test=arg;
	uintn_t flags=gpi_irq_lock(test->instance);
	test->unlocked=true;
	gpi_irq_unlock(test->instance,flags);
	gpi_write(test->instance->gpi,GPI_IRQ_TYPE(test->instance->id),0);
	test->reentered=!gpi_poll_irq(test->instance);
	test->terminate=gpi_terminate(test->instance->channels[0].chan);
	complete(&test->done);
}

static int qcom_gpi_selftest(void){
	unsigned passed=0,failed=0;
	device dev={0};
	gpi_device gpi={.dev=&dev};
	gpi_instance instance={.gpi=&gpi,.id=1};
	gpi_channel*channel=&instance.channels[0];
	gpi_ring ring={.dma=0x120000000ULL,.length=1024,.elements=64};
	unsigned index=0;
	int r=0;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("GPI self test: %s",message);} \
	}while(0)
	check(gpi_i2c_status_error(0x40)==ENXIO,"decode the observed NACK status");
	check(gpi_i2c_status_error(0x100)==EPROTO,"distinguish a protocol error");
	check(gpi_i2c_status_error(0x200)==EAGAIN,"distinguish arbitration loss");
	check(gpi_i2c_status_error(0x140)==EPROTO,"do not hide a protocol error behind NACK");
	check(gpi_i2c_status_error(0)==EIO,"an unspecified hardware error stays generic");
	for(unsigned combination=0;combination<8;combination++){
		uint16_t status=(combination&1?BIT(6):0)|(combination&2?BIT(8):0)|(combination&4?BIT(9):0);
		int error=combination&2?EPROTO:combination&4?EAGAIN:combination&1?ENXIO:EIO;
		check(gpi_i2c_status_error(status)==error,"known status combinations preserve error precedence");
		for(unsigned bit=0;bit<16;bit++){
			if(bit==6||bit==8||bit==9)continue;
			check(gpi_i2c_status_error(status|BIT(bit))==EIO,"unknown status bits cannot request an arbitration retry");
		}
	}
	strlcpy(dev.id,"gpi-test",sizeof(dev.id));
	completion_init(&instance.command_completion,"gpi-test-command");
	spinlock_init(&instance.irq_lock);
	mutex_init(&instance.event_lock,"gpi-test-events");
	mutex_init(&instance.control_lock,"gpi-test-control");
	INIT_WORK(&instance.event_work,gpi_event_work);
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		instance.channels[i].instance=&instance;
		instance.channels[i].chid=i;
		spinlock_init(&instance.channels[i].lock);
		INIT_WORK(&instance.channels[i].retire_work,gpi_retire_work);
	}
	check(!gpi_ring_index_from_low(&ring,0x200003f0U,&index)&&index==63,
		"decode a completion with a ring above 4 GiB");
	check(gpi_ring_index_from_low(&ring,0x20000400U,&index)==EINVAL,
		"reject a completion outside the ring");
	check(gpi_ring_index_from_low(&ring,0x20000001U,&index)==EINVAL,
		"reject an unaligned completion");
	check(!qcom_gpi_probe_prep_nop(NULL)&&errno==EINVAL,
		"reject a NOP probe without a GPI channel");
	check(!qcom_gpi_channels_paired(NULL,NULL),"unrelated DMA channels cannot share GPI recovery");
	dma_chan core={.private=channel};
	channel->chan=&core;
	channel->resources=true;
	channel->protocol=QCOM_GPI_I2C;
	gpi_i2c_config peripheral={.set_config=true,.pack_enable=3,.cycle_count=22,
		.high_count=5,.low_count=11,.clk_div=2,.addr=0x49,.stretch=true,.rx_len=1,.op=I2C_WRITE};
	dma_slave_config config={.peripheral_config=&peripheral,.peripheral_size=sizeof(peripheral)};
	if(gpi_config(&core,&config))return ENOMEM;
	dma_sg sg={.addr=0x1fc59e000ULL,.len=1};
	gpi_desc*write=(gpi_desc*)gpi_prep_slave_sg(&core,&sg,1,DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT);
	/* Linux's three little-endian TREs for a 400 kHz one-byte write. */
	const uint32_t expected[]={0x0316050bU,0,2,0x00220001U,
		0x04004901U,0,1,0x00200001U,0xfc59e000U,1,1,0x00100200U};
	check(write&&write->tre_count==3&&!memcmp(write->tres,expected,sizeof(expected)),
		"match Linux CONFIG0/GO/DMA words for the first stretched one-byte write");
	free(write);
	free(channel->peripheral_config);
	channel->peripheral_config=NULL;
	for(unsigned variant=0;variant<2;variant++){
		gpi.ee_offset=variant?0x10000U:0;
		gpi.size=0x28000U-gpi.ee_offset;
		if(!(gpi.base=zalloc(gpi.size)))return ENOMEM;
		check(gpi_offset_valid(&gpi,GPI_CH_CONTEXT(1,0))&&
			!gpi_offset_valid(&gpi,gpi.ee_offset+(unsigned)gpi.size),
			"validate both EE register windows");
		channel->ring=ring;
		channel->seid=6,channel->protocol=QCOM_GPI_I2C;
		gpi_program_channel(channel);
		check(gpi_read(&gpi,GPI_CH_CONTEXT(1,0))==0x1000000aU&&
			gpi_read(&gpi,GPI_CH_CONTEXT(1,0)+GPI_CONTEXT_BASE_MSB)==1&&
			gpi_read(&gpi,GPI_CH_DOORBELL(1,0)+4)==1&&
			gpi_read(&gpi,GPI_CH_SCRATCH(1,0,0))==0x10036U,
			"program ring address, direction, pair, protocol and SE in either EE");
		gpi_write(&gpi,GPI_CH_CONTEXT(1,0),GPI_STATE_ALLOCATED<<20);
		check(gpi_channel_command(&instance,channel,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false)==ETIMEDOUT,
			"unchanged state cannot complete a command without a cause");
		for(unsigned state=GPI_STATE_STARTED;state<=GPI_STATE_ERROR;state++){
			if(state!=GPI_STATE_STARTED&&state!=GPI_STATE_STOPPING&&state!=GPI_STATE_ERROR)continue;
			completion_reinit(&instance.command_completion);
			instance.state=GPI_SW_PREPARE;
			instance.command_waiting=true;
			instance.command_is_event=false;
			instance.command_chid=0;
			instance.command_opcode=GPI_CH_CMD_STOP;
			instance.command_expected=GPI_STATE_STOPPED;
			instance.command_observed=false;
			gpi_write(&gpi,GPI_CH_CONTEXT(1,0),state<<20);
			gpi_write(&gpi,GPI_CH_IRQ_SOURCE(1),BIT(0));
			gpi_write(&gpi,GPI_IRQ_TYPE(1),GPI_IRQ_CH_CTRL);
			gpi_write(&gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
			check(gpi_irq(0,&instance),"claim the channel control interrupt");
			(void)flush_work(&instance.event_work);
			check(instance.command_observed==(state!=GPI_STATE_STOPPING),
				"wake on final or error state, wait on STOP_IN_PROC");
			/* RAM leaves W1C status asserted, exercising the stuck IRQ limit. */
			check(!gpi_read(&gpi,GPI_IRQ_TYPE_MASK(1))&&instance.state==GPI_SW_FAULTED,
				"mask a stuck cause before returning from the interrupt");
		}
		gpi_write(&gpi, GPI_GLOBAL_IRQ_STATUS(1), 1);
		gpi_write(&gpi, GPI_ERROR_LOG(1), 0x1234);
		uint32_t error_log = 0;

		check(gpi_process_global_error(&instance, &error_log) == 1 &&
		      error_log == 0x1234 && instance.irq_error_log == 0x1234 &&
		      !gpi_read(&gpi, GPI_ERROR_LOG(1)),
			"consume a global status and retain its log without faulting");
		gpi_write(&gpi, GPI_GENERAL_IRQ_STATUS(1), 0xf);
		check(gpi_process_general_error(&instance)==0xf,
			"consume general controller status without stopping DMA");
		gpi_write(&gpi, GPI_GENERAL_IRQ_STATUS(1), 0);
		if(!variant)check(!instance.trace_irq_count,"boot command IRQs cannot consume a transfer trace budget");
		gpi_ring submitted={.length=1024,.elements=64};
		submitted.base=dma_alloc_coherent(&dev,submitted.length,&submitted.dma);
		if(!submitted.base){free(gpi.base);return ENOMEM;}
		channel->ring=submitted;
		channel->ring.configured=true;
		gpi_program_channel(channel);
		unsigned sequence=instance.transfer_sequence;
		instance.probe_armed=false;
		instance.probe_doorbell=0;
		check(!gpi_probe_prep_nop(channel)&&errno==EINVAL,
			"refuse a NOP on an unarmed channel");
		for(unsigned transfer=0;transfer<2;transfer++){
			channel->failed=false;
			instance.state=GPI_SW_ACTIVE;
			instance.probe_armed=!!transfer;
			gpi_desc*issued=transfer?(gpi_desc*)gpi_probe_prep_nop(channel):
				zalloc(sizeof(*issued)+sizeof(gpi_tre));
			if(!issued){dma_free_coherent(&dev,submitted.length,submitted.base,submitted.dma);free(gpi.base);return ENOMEM;}
			if(transfer){
				const uint32_t nop[]={0,0,0,0x00010100U};
				check(issued->tx.chan==&core&&issued->tre_count==1&&!issued->length&&
					!memcmp(issued->tres,nop,sizeof(nop)),
					"emit only a NOP with IEOB and no serial command or buffer");
			}else{
				issued->tre_count=1;
				issued->tres[0].word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_DMA));
			}
			channel->pending_head=channel->pending_tail=issued;
			if(transfer)check(!gpi_probe_prep_nop(channel)&&errno==EBUSY,
				"refuse a NOP while a descriptor is pending");
			gpi_write(&gpi,GPI_IRQ_TYPE(1),0);
			gpi_write(&gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
			gpi_issue_pending(&core);
			if(transfer)check(!gpi_probe_prep_nop(channel)&&errno==EBUSY,
				"refuse a NOP while a descriptor is active");
			check(instance.probe_doorbell==(transfer?sequence+transfer+1U:0U),
				"publish a returned doorbell only for an armed probe");
			check(instance.transfer_sequence==sequence+transfer+1&&!instance.trace_irq_count&&!instance.trace_poll_count,
				"each submitted ring batch opens a fresh IRQ trace budget");
			(void)gpi_irq(0,&instance);
			check(instance.trace_irq_count==transfer&&!spinlock_locked(&instance.irq_lock)&&instance.irq_lock.cpu==UINTN_MAX,
				"trace the transfer IRQ and release its lock and owner");
			(void)gpi_poll_irq(&instance);
			check(instance.trace_irq_count==transfer&&instance.trace_poll_count==transfer,
				"polling cannot consume the hardware IRQ's trace budget");
			free(channel->active_head);
			channel->active_head=channel->active_tail=NULL;
			channel->ring.read=channel->ring.write;
		}
		channel->chid=GPI_RX_CHANNEL;
		check(!gpi_probe_prep_nop(channel)&&errno==EINVAL,
			"refuse a NOP on the receive channel");
		channel->chid=GPI_TX_CHANNEL;
		instance.state=GPI_SW_PAUSED;
		check(!gpi_probe_prep_nop(channel)&&errno==EBUSY,
			"refuse a NOP while the instance is paused");
		instance.state=GPI_SW_ACTIVE;
		gpi_i2c_config isolated=peripheral;
		isolated.rx_len=0,isolated.stretch=false;
		for(unsigned go=0;go<2;go++){
			gpi_desc*control=(gpi_desc*)gpi_probe_prep_i2c(channel,&isolated,!!go);
			const uint32_t config_words[]={0x0316050bU,0,2,go?0x00220001U:0x00220100U};
			const uint32_t go_words[]={0x00004901U,0,0,0x00200100U};
			check(control&&control->tre_count==go+1U&&!control->length&&
				!memcmp(control->tres,config_words,sizeof(config_words))&&
				(!go||!memcmp(&control->tres[1],go_words,sizeof(go_words)))&&
				!channel->peripheral_config,
				"emit CONFIG0 or CONFIG0/zero-length GO with terminal IEOB and no DMA");
			if(control)(void)gpi_free_descriptor(&control->tx);
		}
		isolated.rx_len=1;
		check(!gpi_probe_prep_i2c(channel,&isolated,true)&&errno==EINVAL,
			"reject a GO needing data in a no-DMA probe");
		isolated.rx_len=0,isolated.stretch=true;
		check(!gpi_probe_prep_i2c(channel,&isolated,true)&&errno==EINVAL,
			"reject a zero-length GO that holds the bus");
		isolated.stretch=false;
		channel->protocol=QCOM_GPI_SPI;
		check(!gpi_probe_prep_i2c(channel,&isolated,false)&&errno==EINVAL,
			"reject an I2C control probe on another protocol");
		channel->protocol=QCOM_GPI_I2C;
		instance.probe_armed=false;
		check(!gpi_probe_prep_i2c(channel,&isolated,false)&&errno==EINVAL,
			"reject an unarmed I2C control probe");
		instance.probe_armed=true;
		channel->ring.configured=true;
		instance.channels[1].instance=&instance;
		instance.channels[1].chid=1;
		instance.channels[1].ring=channel->ring;
		gpi_program_channel(&instance.channels[1]);
		instance.event_ring=channel->ring;
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_LENGTH,submitted.length);
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_BASE_LSB,(uint32_t)submitted.dma);
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_BASE_MSB,(uint32_t)(submitted.dma>>32));
		check(!gpi_probe_snapshot(&instance,"test"),"verify coherent ring backing and RAM contexts in both EE layouts");
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_LENGTH,0);
		check(gpi_probe_snapshot(&instance,"test")==EIO,"reject an incorrect hardware ring length");
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_LENGTH,submitted.length);
		instance.event_ring.base++;
		check(gpi_probe_snapshot(&instance,"test")==EFAULT,"reject a DMA address that resolves to a different ring byte");
		memzero(&instance.event_ring,sizeof(instance.event_ring));
		memzero(&instance.channels[1].ring,sizeof(instance.channels[1].ring));
		dma_free_coherent(&dev,submitted.length,submitted.base,submitted.dma);
		channel->ring=ring;
		gpi_program_channel(channel);
		gpi_callback_test callback={.instance=&instance};
		completion_init(&callback.done,"gpi-test-callback");
		gpi_ring*events=&instance.event_ring;
		events->length=64,events->elements=4;
		events->base=dma_alloc_coherent(&dev,events->length,&events->dma);
		gpi_desc*desc=zalloc(sizeof(*desc));
		if(!events->base||!desc){
			if(events->base)dma_free_coherent(&dev,events->length,events->base,events->dma);
			free(desc);
			free(gpi.base);
			return ENOMEM;
		}
		events->configured=true,events->read=0,events->write=3;
		uint32_t*event=(uint32_t*)events->base;
		event[0]=gpi_le32(gpi_ring_dma_low(&ring,variant?0:2));
		event[2]=gpi_le32((variant?GPI_COMPLETION_EOB:GPI_COMPLETION_SUCCESS)<<24);
		event[3]=gpi_le32(GPI_EVENT_XFER_COMPLETE<<16);
		dma_sync_single_for_device(&dev,events->dma,events->length,DMA_BIDIRECTIONAL);
		desc->tx.cookie=123,desc->tx.callback=gpi_test_callback,desc->tx.callback_param=&callback;
		desc->tre_count=variant?1:3;
		channel->ring=ring;
		channel->ring.read=0,channel->ring.write=desc->tre_count;
		channel->failed=false;
		channel->completed_cookie=0;
		channel->active_head=channel->active_tail=desc;
		instance.state=GPI_SW_ACTIVE;
		unsigned calls=instance.irq_calls;
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,gpi_ring_dma_low(events,1));
		gpi_write(&gpi,GPI_IRQ_TYPE(1),GPI_IRQ_IEOB);
		gpi_write(&gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
		check(!mutex_lock(&instance.event_lock),"hold event processing while dispatching the interrupt");
		uintn_t irq_flags=irq_save();
		check(gpi_poll_irq(&instance),"drain IEOB during recovery without a delivered IRQ");
		check(channel->completed_cookie==0&&!(gpi_read(&gpi,GPI_IRQ_TYPE_MASK(1))&GPI_IRQ_IEOB),
			"IRQ only masks IEOB and queues work while its consumer is busy");
		irq_restore(irq_flags);
		instance.irq_line_enabled=true;
		check(!gpi_poll_irq(&instance),"command polling returns while the event worker waits for its mutex");
		instance.irq_line_enabled=false;
		mutex_unlock(&instance.event_lock);
		(void)flush_work(&instance.event_work);
		(void)flush_work(&channel->retire_work);
		check(channel->completed_cookie==123&&callback.done.done==1,
			"polled event retires the descriptor and completes through its worker");
		if(variant)check(gpi_tx_status(&core,123,NULL)==DMA_TX_COMPLETE,
			"a single TRE EOB event completes a NOP cookie");
		check(callback.unlocked&&callback.reentered,"a descriptor callback reenters polling with the IRQ lock released");
		check(instance.irq_calls==calls,"distinguish recovery polling from IRQ delivery");
		(void)flush_work(&instance.event_work);
		gpi_write(&gpi,GPI_IRQ_TYPE(1),0);
		check(gpi_irq(0,&instance),"claim a late interrupt for the polled event");
		check(!gpi_irq(0,&instance),"a polled event only accounts for one late interrupt");
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,gpi_ring_dma_low(events,events->elements));
		check(gpi_mark_stale_events(channel)==EINVAL,
			"propagate an invalid event RP before descriptors can be freed");
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,gpi_ring_dma_low(events,events->read));
		check(!gpi_mark_stale_events(channel),"release the event lock after a stale-ring error");
		instance.probe_armed=false;
		instance.trace_irq_count=instance.trace_poll_count=0;
		desc=zalloc(sizeof(*desc));
		if(!desc)return ENOMEM;
		desc->tx.cookie=124,desc->tx.callback=gpi_test_callback,desc->tx.callback_param=&callback;
		desc->tre_count=1;
		channel->active_head=channel->active_tail=desc;
		channel->ring.read=0,channel->ring.write=1;
		event=(uint32_t*)(events->base+(size_t)events->read*GPI_ELEMENT_SIZE);
		event[0]=gpi_le32(gpi_ring_dma_low(&ring,0));
		event[1]=0;
		event[2]=gpi_le32(GPI_COMPLETION_ERROR<<24);
		event[3]=gpi_le32((GPI_EVENT_XFER_COMPLETE<<16)|BIT(6));
		dma_sync_single_for_device(&dev,events->dma,events->length,DMA_BIDIRECTIONAL);
		gpi_write(&gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,
			gpi_ring_dma_low(events,(events->read+1U)&(events->elements-1U)));
		gpi_write(&gpi,GPI_IRQ_TYPE(1),GPI_IRQ_IEOB);
		gpi_write(&gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
		uint64_t nack_start=timer_read_milliseconds();
		gpi_reset_test reset={.instance=&instance,.serialized=true};
		INIT_WORK(&reset.work,gpi_test_reset_work);
		completion_init(&reset.ready,"gpi-test-reset-ready");
		instance.irq_line_enabled=true;
		instance.state=GPI_SW_ACTIVE;
		gpi_write(&gpi,GPI_CH_CONTEXT(1,0),GPI_STATE_ERROR<<20);
		gpi_write(&gpi,GPI_CH_COMMAND(1),UINT32_MAX);
		if(!queue_work(system_wq,&reset.work))return EIO;
		if(wait_for_completion_timeout(&reset.ready,250U))return ETIMEDOUT;
		(void)gpi_poll_irq(&instance);
		(void)flush_work(&instance.event_work);
		check(instance.recovery_needed||
			__atomic_load_n(&reset.commands,__ATOMIC_ACQUIRE)==3,
			"a hardware NACK requests controller recovery");
		if(__atomic_load_n(&reset.commands,__ATOMIC_ACQUIRE)!=3&&!instance.quiescing)
			(void)gpi_reset(&core,true);
		uint64_t recovery_deadline=timer_read_milliseconds()+2000U;
		while(__atomic_load_n(&reset.commands,__ATOMIC_ACQUIRE)!=3&&
			timer_read_milliseconds()<recovery_deadline)task_msleep(1);
		__atomic_store_n(&reset.stop,true,__ATOMIC_RELEASE);
		(void)flush_work(&reset.work);
		(void)flush_work(&channel->retire_work);
		dma_tx_state result={0};
		check(gpi_tx_status(&core,124,&result)==DMA_TX_ERROR&&result.error==ENXIO,
			"a hardware NACK event preserves its errno through DMA status");
		check(gpi_tx_status(&core,123,&result)==DMA_TX_COMPLETE&&!result.error,
			"an older successful cookie cannot inherit the next transfer's NACK");
		check(!instance.trace_irq_count&&!instance.trace_poll_count,
			"ordinary errors do not enable synchronous IRQ diagnostics");
		if(__atomic_load_n(&reset.commands,__ATOMIC_ACQUIRE)==3&&
			instance.state==GPI_SW_ACTIVE)passed++;
		else{
			failed++;
			log_error("GPI self test: recovery used %u commands and left state %u",
				__atomic_load_n(&reset.commands,__ATOMIC_RELAXED),
				(unsigned)instance.state);
		}
		check(callback.terminate==EBUSY,"callback reentry cannot synchronously cancel its own worker");
		check(__atomic_load_n(&reset.serialized,__ATOMIC_ACQUIRE),
			"exclude event consumption across every recovery command");
		uint64_t nack_ms=timer_read_milliseconds()-nack_start;
		check(nack_ms<250U,"NACK completion and recovery finish without a command timeout");
		log_info("GPI NACK recovery: %"FMT_U64" ms, diagnostics off",nack_ms);
		gpi_desc*later=zalloc(sizeof(*later));
		desc=zalloc(sizeof(*desc));
		if(!desc||!later){free(desc);free(later);return ENOMEM;}
		desc->tx.cookie=125,desc->tre_count=1,desc->next=later;
		later->tx.cookie=126,later->tre_count=1;
		channel->active_head=desc,channel->active_tail=later;
		channel->ring.read=0,channel->ring.write=2;
		channel->result_cookie=125,channel->result=EPROTO,channel->failed=true;
		instance.state=GPI_SW_FAULTED,instance.irq_line_enabled=false;
		gpi_write(&gpi,GPI_CH_CONTEXT(1,0),GPI_STATE_ERROR<<20);
		gpi_write(&gpi,GPI_CH_IRQ_SOURCE(1),0);
		check(gpi_reset(&core,true)!=0&&channel->active_head==desc&&desc->next==later&&
			!channel->retired_head&&gpi_tx_status(&core,126,NULL)==DMA_TX_IN_PROGRESS,
			"failed reset retains hardware-owned descriptors and withholds callbacks");
		reset=(gpi_reset_test){.instance=&instance,.serialized=true};
		INIT_WORK(&reset.work,gpi_test_reset_work);
		completion_init(&reset.ready,"gpi-test-reset-ready");
		instance.irq_line_enabled=true;
		gpi_write(&gpi,GPI_CH_COMMAND(1),UINT32_MAX);
		if(!queue_work(system_wq,&reset.work))return EIO;
		if(wait_for_completion_timeout(&reset.ready,250U))return ETIMEDOUT;
		int retried=gpi_reset(&core,true);
		__atomic_store_n(&reset.stop,true,__ATOMIC_RELEASE);
		(void)flush_work(&reset.work);
		(void)flush_work(&channel->retire_work);
		check(!retried&&!channel->active_head&&reset.commands==3,
			"a later successful reset safely retires the retained descriptors");
		check(gpi_tx_status(&core,125,&result)==DMA_TX_ERROR&&result.error==EPROTO&&
			gpi_tx_status(&core,126,&result)==DMA_TX_ERROR&&result.error==EIO&&
			gpi_tx_status(&core,123,&result)==DMA_TX_COMPLETE&&!result.error,
			"preserve per-cookie protocol errors and earlier successful completion");
		(void)flush_work(&instance.event_work);
		int event_unlocked=mutex_trylock(&instance.event_lock);
		check(!event_unlocked,"release event exclusion after recovery");
		if(!event_unlocked)mutex_unlock(&instance.event_lock);
		instance.irq_line_enabled=false;
		for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
			(void)flush_work(&instance.channels[i].retire_work);
		dma_free_coherent(&dev,events->length,events->base,events->dma);
		memzero(events,sizeof(*events));
		free(gpi.base);
	}
	r=failed?EIO:0;
	log_info("=== Qualcomm GPI self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_gpi,"qcom-gpi","Qualcomm GPI self test",qcom_gpi_selftest,SELFTEST_DEFAULT);
