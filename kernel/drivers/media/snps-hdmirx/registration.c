/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

static int hdmirx_stop_worker(snps_hdmirx*rx){
	int r;
	if(!rx||!rx->worker)return 0;
	__atomic_store_n(&rx->worker_stop,true,__ATOMIC_RELEASE);
	(void)task_wake(rx->worker);
	do r=task_join(rx->worker,NULL); while(r==EINTR);
	if(r){
		dev_warn(rx->dev,"failed to join HDMI RX worker: %s",strerror(r));
		return r;
	}
	rx->worker=NULL;
	return 0;
}

static int hdmirx_probe_cleanup(snps_hdmirx*rx){
	uintn_t flags;
	int r;
	if(!rx)return 0;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->ready=false;
	rx->removing=true;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	hdmirx_media_unregister(rx);
	if((r=hdmirx_stop_worker(rx))!=0)return r;
	if(rx->clocks_enabled){
		(void)mutex_lock_uninterruptible(&rx->control_lock);
		hdmirx_stop_stream_locked(rx,false);
		hdmirx_hpd_control(rx,false);
		hdmirx_disable_all_interrupts(rx);
		mutex_unlock(&rx->control_lock);
	}
	if((r=hdmirx_unregister_irqs(rx))!=0)return r;
	hdmirx_release_capture(rx);
	if(rx->index_reserved){
		hdmirx_release_index(rx->index);
		rx->index_reserved=false;
	}
	hdmirx_put_resources(rx);
	return 0;
}

static int snps_hdmirx_probe(device*dev){
	snps_hdmirx*rx=dev?dev->data:NULL;
	hdmirx_edid edid={0};
	int cleanup,n,r;
	if(unlikely(!dev||!rx||!dev->res||dev->res->next||
		dev->res->length<0x6000U||dev->res->length>SIZE_MAX))return ENODEV;
	memzero(rx,sizeof(*rx));
	rx->dev=dev;
	rx->regs=(uint8_t*)(uintptr_t)dev->res->base;
	rx->regs_size=(size_t)dev->res->length;
	rx->capture_dma=UINT64_MAX;
	rx->hpd_trigger_level_high=!hdmirx_of_bool(dev,"hpd-is-active-low");
	mutex_init(&rx->control_lock,"snps-hdmirx-control");
	spinlock_init(&rx->reg_lock);
	spinlock_init(&rx->dma_lock);
	spinlock_init(&rx->state_lock);
	completion_init(&rx->cr_read_done,"snps-hdmirx-cr-read");
	completion_init(&rx->cr_write_done,"snps-hdmirx-cr-write");
	completion_init(&rx->timer_base_lock,"snps-hdmirx-timer-base");
	completion_init(&rx->avi_packet,"snps-hdmirx-avi");
	rx->event_wait=(wait_queue)wait_queue_initiator("snps-hdmirx-event");
	if((r=hdmirx_get_resources(rx))!=0)goto fail;
	if((r=hdmirx_power_up(rx))!=0)goto fail;
	if((r=hdmirx_register_irqs(rx))!=0)goto fail;
	if((r=hdmirx_initial_hw_setup(rx))!=0)goto fail;
	edid.blocks=sizeof(hdmirx_default_edid)/HDMIRX_EDID_BLOCK_SIZE;
	memcpy(edid.data,hdmirx_default_edid,sizeof(hdmirx_default_edid));
	if((r=hdmirx_set_edid_locked(rx,&edid))!=0)goto fail;
	if((r=hdmirx_reserve_index(&rx->index))!=0)goto fail;
	rx->index_reserved=true;
	n=snprintf(rx->name,sizeof(rx->name),"hdmirx%u",rx->index);
	if(n<0||(size_t)n>=sizeof(rx->name)){r=EOVERFLOW;goto fail;}
	if((r=hdmirx_media_register(rx))!=0)goto fail;
	__atomic_store_n(&rx->worker_stop,false,__ATOMIC_RELEASE);
	rx->worker=task_create_kernel_ex("snps-hdmirx",hdmirx_worker,rx,
		TASK_PRIORITY_DEFAULT,false);
	if(!rx->worker){r=errno?:ENOMEM;goto fail;}
	if((r=task_start(rx->worker))!=0){
		task_free(rx->worker);
		rx->worker=NULL;
		goto fail;
	}
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->ready=true;
	rx->removing=false;
	rx->signal_dirty=true;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	dev_info(dev,"Synopsys HDMI receiver registered with the media framework");
	return 0;
fail:
	cleanup=hdmirx_probe_cleanup(rx);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int snps_hdmirx_remove(device*dev){
	snps_hdmirx*rx=dev?dev->data:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!rx))return EINVAL;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->ready=false;
	rx->removing=true;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if((r=hdmirx_stop_worker(rx))!=0)return r;
	hdmirx_media_unregister(rx);
	(void)mutex_lock_uninterruptible(&rx->control_lock);
	hdmirx_stop_stream_locked(rx,false);
	hdmirx_hpd_control(rx,false);
	hdmirx_disable_all_interrupts(rx);
	mutex_unlock(&rx->control_lock);
	if((r=hdmirx_unregister_irqs(rx))!=0)return r;
	hdmirx_release_capture(rx);
	if(rx->index_reserved){
		hdmirx_release_index(rx->index);
		rx->index_reserved=false;
	}
	hdmirx_put_resources(rx);
	return 0;
}

static of_match snps_hdmirx_matches[]={{
	"rockchip,rk3588-hdmirx-ctrler",(const void*)1},{NULL,NULL},
};

static driver snps_hdmirx_driver={
	.id="snps-hdmirx",
	.name="Synopsys DesignWare HDMI receiver",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(snps_hdmirx),
	.of=snps_hdmirx_matches,
	.features={.mmio=true,.irq=true},
	.probe=snps_hdmirx_probe,
	.remove=snps_hdmirx_remove,
};

REGISTER_DRIVER(snps_hdmirx_driver);
