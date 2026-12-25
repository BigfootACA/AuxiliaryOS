/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "sun6i-dma-selftest"
#include"../../drivers/soc/dma/sun6i-dma/sun6i-dma.h"
#include<kernel/tests/selftest.h>

#define TEST_CHANNELS 2U

typedef struct sun6i_fixture{
	device dev;
	sun6i_dma dma;
	sun6i_dma_pchan pchans[TEST_CHANNELS];
	sun6i_dma_chan states[TEST_CHANNELS];
	dma_chan channels[TEST_CHANNELS];
	uint32_t registers[0x400];
	unsigned callbacks;
	bool mapped;
}sun6i_fixture;

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

/* runs in the interrupt, after the other channel's transfer was dealt with */
static void transfer_done(void*argument){
	sun6i_fixture*fixture=argument;
	fixture->callbacks++;
	fixture->mapped=dma_device_has_mappings(&fixture->dev);
}

static dma_cookie_t start(sun6i_fixture*fixture,unsigned channel){
	dma_chan*chan=&fixture->channels[channel];
	dma_async_tx_descriptor*tx=sun6i_prep_memcpy(chan,0x2000,0x1000,64,0);
	dma_cookie_t cookie;
	if(!tx)return DMA_COOKIE_INVALID;
	if(channel){
		/* Only the first transfer is to hold link items during the callback. */
		sun6i_dma_desc*desc=(sun6i_dma_desc*)tx;
		dma_free_coherent(&fixture->dev,desc->lli_bytes,desc->lli,desc->lli_dma);
		desc->lli=NULL;
		tx->callback=transfer_done,tx->callback_param=fixture;
	}
	cookie=sun6i_dma_ops.tx_submit(tx);
	sun6i_dma_ops.issue_pending(chan);
	return cookie;
}

static int sun6i_dma_selftest(void){
	static const sun6i_dma_config config={.max_drq=31,.src_bursts=BIT(1)|BIT(8),.dst_bursts=BIT(1)|BIT(8)};
	sun6i_fixture*fixture=zalloc(sizeof(*fixture));
	dma_cookie_t cookies[TEST_CHANNELS];
	sun6i_dma*d;
	uintn_t flags;
	bool handled;
	if(!fixture)return ENOMEM;
	passed=failed=0;
	d=&fixture->dma;
	d->dev=&fixture->dev;
	d->cfg=&config;
	d->base=(uint8_t*)fixture->registers;
	d->size=sizeof(fixture->registers);
	d->pchans=fixture->pchans;
	d->vchans=fixture->states;
	d->pchan_count=d->vchan_count=TEST_CHANNELS;
	d->irq_groups=1;
	d->engine.next_cookie=1;
	spinlock_init(&d->lock);
	spinlock_init(&d->engine.lock);
	INIT_WORK(&d->retire_work,sun6i_retire_work);
	for(unsigned i=0;i<TEST_CHANNELS;i++){
		fixture->states[i]=(sun6i_dma_chan){.controller=d,.chan=&fixture->channels[i],.pchan=UINT_MAX};
		fixture->channels[i]=(dma_chan){.dev=&fixture->dev,.private=&fixture->states[i]};
	}
	for(unsigned i=0;i<TEST_CHANNELS;i++)cookies[i]=start(fixture,i);
	check(cookies[0]&&cookies[1]&&fixture->states[0].active&&fixture->states[1].active,"start two transfers");
	sun6i_write(d,SUN6I_IRQ_STATUS(0),SUN6I_IRQ_QUEUE|SUN6I_IRQ_QUEUE<<SUN6I_IRQ_WIDTH);
	flags=irq_save();
	handled=sun6i_dma_irq_handler(0,d);
	irq_restore(flags);
	check(handled&&fixture->callbacks==1,"finish both transfers in one interrupt");
	check(fixture->mapped,"do not free link items in the interrupt");
	check(sun6i_dma_ops.tx_status(&fixture->channels[0],cookies[0],NULL)==DMA_TX_COMPLETE&&
		sun6i_dma_ops.tx_status(&fixture->channels[1],cookies[1],NULL)==DMA_TX_COMPLETE,
		"report both transfers complete");
	(void)flush_work(&d->retire_work);
	check(!dma_device_has_mappings(&fixture->dev),"free the link items afterwards");
	cookies[0]=start(fixture,0);
	check(cookies[0]&&!sun6i_dma_ops.terminate_all(&fixture->channels[0]),"stop a running transfer");
	(void)flush_work(&d->retire_work);
	check(!dma_device_has_mappings(&fixture->dev)&&!fixture->states[0].active&&fixture->callbacks==1,
		"free a stopped transfer without its callback");
	free(fixture);
	log_info("sun6i DMA self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	sun6i_dma,"sun6i-dma",
	"sun6i DMA interrupt and descriptor retirement",sun6i_dma_selftest,SELFTEST_DEFAULT
);
