/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/soc/dma/qcom-bam/qcom-bam.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>

static unsigned bam_test_callbacks;

typedef struct bam_test_callback_gate{
	completion entered;
	completion release;
	bool freed;
	bool observed_freed;
}bam_test_callback_gate;

typedef struct bam_test_terminate_waiter{
	dma_chan*chan;
	int result;
	bool started;
	bool done;
}bam_test_terminate_waiter;

static void bam_test_callback(void*arg){
	(void)arg;
	bam_test_callbacks++;
}

static void bam_test_held_callback(void*arg){
	bam_test_callback_gate*gate=arg;
	complete(&gate->entered);
	(void)selftest_wait_completion(&gate->release);
	__atomic_store_n(&gate->observed_freed,
		__atomic_load_n(&gate->freed,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
}

static int bam_test_terminate_thread(void*arg){
	bam_test_terminate_waiter*waiter=arg;
	__atomic_store_n(&waiter->started,true,__ATOMIC_RELEASE);
	waiter->result=bam_terminate(waiter->chan);
	__atomic_store_n(&waiter->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int qcom_bam_selftest(void){
	unsigned passed=0,failed=0;
	device dev={0};
	bam_device bam={0};
	bam_channel*channels=NULL;
	bam_channel*channel;
	dma_chan core={0};
	uint8_t*mmio=NULL;
	int r=0;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("BAM self test: %s",message);} \
	}while(0)
	strlcpy(dev.id,"bam-test",sizeof(dev.id));
	spinlock_init(&bam.hw_lock);
	spinlock_init(&bam.engine.lock);
	bam.dev=&dev;
	bam.ee=0;
	bam.engine.next_cookie=1;
	if(!(channels=zalloc(2U*sizeof(*channels)))||
		!(mmio=zalloc(0x20000U))){free(channels);free(mmio);return ENOMEM;}
	bam.channels=channels;
	bam.channel_count=2;
	bam.base=mmio;
	bam.size=0x20000U;
	channel=&channels[1];
	channel->bam=&bam;
	channel->id=1;
	spinlock_init(&channel->lock);
	INIT_WORK(&channel->retire_work,bam_retire_work);
	core.dev=&dev;
	core.id=channel->id;
	core.private=channel;
	bam.engine.channels=&core;
	bam.engine.channel_count=1;
	{
		const bam_reg_offset*layouts[]={bam_v1_3,bam_v1_4,bam_v1_7,bam_v2_0};
		for(unsigned layout=0;layout<4;layout++){
			size_t last=0;
			bam_reg last_reg=BAM_CTRL;
			bool valid=true;
			bam.layout=layouts[layout];
			bam.size=0x20000U;
			for(unsigned reg=0;reg<BAM_REG_COUNT;reg++){
				size_t offset=bam_register_offset(&bam,0,(bam_reg)reg);
				if(!bam_register_valid(&bam,0,(bam_reg)reg))valid=false;
				if(offset>=last)last=offset,last_reg=(bam_reg)reg;
			}
			check(valid,"every register of a layout is inside its window");
			bam.size=last+sizeof(uint32_t);
			check(bam_register_valid(&bam,0,last_reg),
				"accept the last register ending exactly at the window end");
			bam.size=last+sizeof(uint32_t)-1U;
			check(!bam_register_valid(&bam,0,last_reg),
				"reject a register window that ends one byte short");
			bam.size=0x20000U;
		}
		bam.layout=bam_v2_0;
		check(bam_register_offset(&bam,0,BAM_P_CTRL)==0xc000U&&
			bam_register_offset(&bam,1,BAM_P_CTRL)==0xd000U&&
			bam_register_offset(&bam,2,BAM_P_CTRL)==0xe000U,
			"place BAM 2.0 pipe 0/1/2 at 0xc000/0xd000/0xe000");
		bam.layout=bam_v1_7;
		check(bam_register_offset(&bam,0,BAM_P_CTRL)==0x13000U,
			"keep the 1.7 pipe base distinct from the 2.0 layout");
		bam.layout=bam_v2_0;
		bam.ee=1;
		check(bam_register_offset(&bam,0,BAM_IRQ_SRCS_MSK_EE)==0x4004U&&
			bam_register_offset(&bam,0,BAM_P_CTRL)==0xc000U,
			"scale EE registers but not pipe registers by the EE offset");
		bam.ee=0;
	}
	check(bam_owns_global_reset(&bam),
		"a locally owned BAM resets its global state");
	bam.controlled_remotely=true;
	check(!bam_owns_global_reset(&bam),
		"never reset a BAM another EE controls");
	bam.controlled_remotely=false;
	bam.powered_remotely=true;
	check(!bam_owns_global_reset(&bam),
		"never reset a BAM another EE powers");
	bam.powered_remotely=false;
	{
		dma_sg split[]={
			{.addr=0x1000,.len=BAM_MAX_DESC_BYTES},
			{.addr=0x3000,.len=16},
		};
		dma_sg crossing={.addr=0x1000,.len=BAM_MAX_DESC_BYTES+1U};
		dma_sg overflow={.addr=UINT32_MAX,.len=2};
		dma_sg high={.addr=0x100000000ULL,.len=4};
		dma_sg empty={.addr=0x1000,.len=0};
		bam_desc*desc=(bam_desc*)bam_prep_slave_sg(&core,split,2,
			DMA_MEM_TO_DEV,DMA_PREP_FENCE|DMA_PREP_INTERRUPT|DMA_PREP_CMD);
		check(desc&&desc->count==2&&desc->length==BAM_MAX_DESC_BYTES+16U&&
			desc->final_flags==(BAM_DESC_NWD|BAM_DESC_EOT)&&
			bam_le16(desc->hw[0].flags)==BAM_DESC_CMD&&
			bam_le16(desc->hw[0].size)==BAM_MAX_DESC_BYTES&&
			bam_le32(desc->hw[1].address)==0x3000U&&
			bam_le16(desc->hw[1].size)==16U,
			"keep one SG entry per descriptor and encode NWD/EOT/CMD");
		check(!bam_free_descriptor(&desc->tx),
			"free an unsubmitted descriptor through the BAM operation");
		desc=(bam_desc*)bam_prep_slave_sg(&core,&crossing,1,
			DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT);
		check(desc&&desc->count==2&&
			bam_le32(desc->hw[1].address)==0x1000U+BAM_MAX_DESC_BYTES&&
			bam_le16(desc->hw[1].size)==1U,
			"split an SG entry across the descriptor size boundary");
		check(!bam_free_descriptor(&desc->tx),
			"free a split unsubmitted descriptor");
		check(!bam_prep_slave_sg(&core,&overflow,1,DMA_MEM_TO_DEV,0)&&
			!bam_prep_slave_sg(&core,&high,1,DMA_MEM_TO_DEV,0)&&
			!bam_prep_slave_sg(&core,&empty,1,DMA_MEM_TO_DEV,0),
			"reject addresses and lengths a 32-bit BAM cannot encode");
	}
	channel->fifo=dma_alloc_coherent(&dev,BAM_DESC_FIFO_BYTES,&channel->fifo_dma);
	if(!channel->fifo){free(channels);free(mmio);return ENOMEM;}
	{
		dma_sg buffer={.addr=0x5000,.len=BAM_MAX_DESC_BYTES+16U};
		bam_desc*desc=(bam_desc*)bam_prep_slave_sg(&core,&buffer,1,
			DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT);
		dma_cookie_t cookie;
		dma_tx_state state={0};
		if(!desc){free(channels);free(mmio);return ENOMEM;}
		desc->tx.callback=bam_test_callback;
		cookie=bam_submit(&desc->tx);
			check(bam_free_descriptor(&desc->tx)==EBUSY,
				"reject freeing a submitted descriptor");
		channel->initialized=true;
		channel->hw_direction=DMA_MEM_TO_DEV;
		channel->head=channel->tail=BAM_RING_ENTRIES-2U;
		channel->used=0;
		bam_issue_pending(&core);
		check(cookie&&channel->tail==0&&channel->used==2&&
			channel->active_head==desc,
			"wrap the descriptor ring back to its first entry");
		check(!bam_le16(channel->fifo[BAM_RING_ENTRIES-2U].flags)&&
			bam_le16(channel->fifo[BAM_RING_ENTRIES-1U].flags)==
			(BAM_DESC_INT|BAM_DESC_EOT)&&
			bam_read(&bam,channel->id,BAM_P_EVNT_REG)==0,
			"publish the wrapped event pointer after the last entry");
		check(bam_tx_status(&core,cookie,&state)==DMA_TX_IN_PROGRESS&&
			state.residue==BAM_MAX_DESC_BYTES+16U&&state.transferred==0,
			"report the full residue before the completion interrupt");
		bam_write(&bam,0,BAM_IRQ_SRCS_EE,BIT(channel->id));
		bam_write(&bam,channel->id,BAM_P_IRQ_STTS,BAM_PIPE_IRQ_END);
		bam_write(&bam,channel->id,BAM_P_SW_OFSTS,0);
		check(bam_irq(0,&bam),"claim the wrapped pipe completion");
		(void)flush_work(&channel->retire_work);
		check(bam_test_callbacks==1&&channel->head==0&&channel->used==0&&
			bam_tx_status(&core,cookie,NULL)==DMA_TX_COMPLETE,
			"retire the wrapped descriptor exactly once after EOT");
		desc=(bam_desc*)bam_prep_slave_sg(&core,&buffer,1,
			DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT);
		if(!desc){free(channels);free(mmio);return ENOMEM;}
		cookie=bam_submit(&desc->tx);
		bam_issue_pending(&core);
		check(bam_tx_status(&core,cookie,&state)==DMA_TX_IN_PROGRESS&&
			state.residue==BAM_MAX_DESC_BYTES+16U,
			"leave an uncompleted transfer in progress until timeout handling");
		check(!bam_terminate(&core)&&!channel->pending_head&&
			!channel->active_head&&!channel->used&&
			bam_tx_status(&core,cookie,NULL)==DMA_TX_UNKNOWN,
			"terminate drops an uncompleted transfer without a callback");
		(void)flush_work(&channel->retire_work);
		check(bam_test_callbacks==1,"termination does not run completion callbacks");
	}
	{
		bam_test_callback_gate gate={0};
		bam_test_terminate_waiter waiter={.chan=&core};
		dma_sg buffer={.addr=0x6000,.len=16};
		bam_desc*desc=(bam_desc*)bam_prep_slave_sg(&core,&buffer,1,
			DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT);
		task*thread=NULL;
		bool started=false,returned_early=false;
		completion_init(&gate.entered,"bam-callback-entered");
		completion_init(&gate.release,"bam-callback-release");
		if(!desc){free(channels);free(mmio);return ENOMEM;}
		desc->tx.callback=bam_test_held_callback;
		desc->tx.callback_param=&gate;
		(void)bam_submit(&desc->tx);
		bam_issue_pending(&core);
		bam_write(&bam,0,BAM_IRQ_SRCS_EE,BIT(channel->id));
		bam_write(&bam,channel->id,BAM_P_IRQ_STTS,BAM_PIPE_IRQ_END);
		bam_write(&bam,channel->id,BAM_P_SW_OFSTS,sizeof(bam_hw_desc));
		check(bam_irq(0,&bam),"queue a completed descriptor callback");
		check(!selftest_wait_completion(&gate.entered),
			"hold the completion callback while termination starts");
		thread=task_create_kernel_ex("bam-terminate-test",
			bam_test_terminate_thread,&waiter,TASK_PRIORITY_DEFAULT,false);
		if(thread&&!task_start(thread)){
			started=true;
			selftest_wait_loop_state(
				"BAM terminate worker blocks or returns", "state=running"
			){
				sched_lock_acquire();
				bool settled=thread->state==TASK_SLEEP||
					thread->state==TASK_UNINTERRUPT||
					thread->state==TASK_ZOMBIE;
				sched_lock_release();
				if(settled)break;
				task_msleep(1);
			}
			returned_early=__atomic_load_n(&waiter.done,__ATOMIC_ACQUIRE);
			if(returned_early)
				__atomic_store_n(&gate.freed,true,__ATOMIC_RELEASE);
			complete(&gate.release);
			check(!selftest_task_join(thread,NULL),
				"join the BAM termination waiter");
			thread=NULL;
			if(!returned_early)
				__atomic_store_n(&gate.freed,true,__ATOMIC_RELEASE);
			check(!returned_early&&waiter.result==0&&
				!__atomic_load_n(&gate.observed_freed,__ATOMIC_ACQUIRE),
				"termination waits until the callback stops using its wait context");
		}else{
			if(thread)task_free(thread);
			complete(&gate.release);
			(void)flush_work(&channel->retire_work);
			(void)bam_terminate(&core);
		}
		if(!started)check(false,"start the BAM termination waiter");
	}
	dma_free_coherent(&dev,BAM_DESC_FIFO_BYTES,channel->fifo,channel->fifo_dma);
	free(channels);
	free(mmio);
	r=failed?EIO:0;
	log_info("=== Qualcomm BAM self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_bam,"qcom-bam","Qualcomm BAM self test",
	qcom_bam_selftest,SELFTEST_DEFAULT);
