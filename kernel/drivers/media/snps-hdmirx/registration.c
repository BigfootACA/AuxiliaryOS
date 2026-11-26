/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

static int hdmirx_ioctl_set_edid(snps_hdmirx*rx,uint64_t value,mm_struct*mm){
	struct hdmirx_edid edid;
	bool streaming;
	uintn_t flags;
	int r;
	if(unlikely(!mm||!value))return EFAULT;
	if(mm_copy_from_user(mm,&edid,(uintn_t)value,sizeof(edid)))return EFAULT;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	streaming=rx->streaming;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(streaming)r=EBUSY;
	else r=hdmirx_set_edid_locked(rx,&edid);
	mutex_unlock(&rx->control_lock);
	return r;
}

static int hdmirx_ioctl_cec_addresses(snps_hdmirx*rx,uint64_t value,mm_struct*mm){
	uint16_t addresses;
	int r;
	if(unlikely(!mm||!value))return EFAULT;
	if(mm_copy_from_user(mm,&addresses,(uintn_t)value,sizeof(addresses)))return EFAULT;
	if(addresses&~HDMIRX_CEC_LOG_ADDR_MASK)return EINVAL;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	rx->cec_addresses=addresses;
	hdmirx_write(rx,CEC_ADDR,addresses?(uint32_t)addresses|BIT(15):0);
	mutex_unlock(&rx->control_lock);
	return 0;
}

static int hdmirx_ioctl_cec_transmit(snps_hdmirx*rx,uint64_t value,mm_struct*mm){
	struct hdmirx_cec_message message;
	uint32_t words[4]={0};
	int r;
	if(unlikely(!mm||!value))return EFAULT;
	if(mm_copy_from_user(mm,&message,(uintn_t)value,sizeof(message)))return EFAULT;
	if(!message.len||message.len>HDMIRX_CEC_MAX_MSG_SIZE)return EINVAL;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	completion_reinit(&rx->cec_tx_done);
	rx->cec_tx_status=HDMIRX_CEC_TX_TIMEOUT;
	for(unsigned i=0;i<message.len;i++)
		words[i/4U]|=(uint32_t)message.msg[i]<<((i%4U)*8U);
	hdmirx_write(rx,CEC_TX_COUNT,message.len-1U);
	for(unsigned i=0;i<(message.len+3U)/4U;i++)
		hdmirx_write(rx,CEC_TX_DATA3_0+i*4U,words[i]);
	hdmirx_write(rx,CEC_TX_CONTROL,1);
	r=wait_for_completion_timeout(&rx->cec_tx_done,1000);
	message.status=r==ETIMEDOUT?HDMIRX_CEC_TX_TIMEOUT:rx->cec_tx_status;
	mutex_unlock(&rx->control_lock);
	if(r&&r!=ETIMEDOUT)return r;
	return mm_copy_to_user(mm,(uintn_t)value,&message,sizeof(message))?EFAULT:0;
}

static int hdmirx_ioctl_cec_receive(snps_hdmirx*rx,uint64_t value,mm_struct*mm){
	struct hdmirx_cec_message message;
	uintn_t flags;
	if(unlikely(!mm||!value))return EFAULT;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	if(!rx->cec_used){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		return EAGAIN;
	}
	message=rx->cec_rx[rx->cec_tail];
	rx->cec_tail=(rx->cec_tail+1U)%HDMIRX_CEC_QUEUE_SIZE;
	rx->cec_used--;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	return mm_copy_to_user(mm,(uintn_t)value,&message,sizeof(message))?EFAULT:0;
}

int hdmirx_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	hdmirx_file*opened=fo?fo->private:NULL;
	snps_hdmirx*rx=opened?opened->rx:NULL;
	int r;
	if(result)*result=0;
	if(unlikely(!rx))return EBADF;
	switch(action){
		case HDMIRX_IOC_SET_EDID:
		case HDMIRX_IOC_STREAM_ON:
		case HDMIRX_IOC_STREAM_OFF:
		case HDMIRX_IOC_CEC_SET_ADDRS:
		case HDMIRX_IOC_CEC_TRANSMIT:
			if(!file_has_flag(fo,FILE_WRITE))return EACCES;
			break;
		default:break;
	}
	switch(action){
		case HDMIRX_IOC_GET_STATUS:return hdmirx_ioctl_get_status(rx,value,mm);
		case HDMIRX_IOC_GET_EDID:return hdmirx_ioctl_get_edid(rx,value,mm);
		case HDMIRX_IOC_SET_EDID:return hdmirx_ioctl_set_edid(rx,value,mm);
		case HDMIRX_IOC_STREAM_ON:
			if((r=mutex_lock(&rx->control_lock))!=0)return r;
			r=hdmirx_start_stream_locked(rx,opened);
			mutex_unlock(&rx->control_lock);
			return r;
		case HDMIRX_IOC_STREAM_OFF:
			uintn_t flags;
			if((r=mutex_lock(&rx->control_lock))!=0)return r;
			flags=spinlock_lock_irqsave(&rx->state_lock);
			if(rx->streaming&&rx->stream_owner!=opened){
				spinlock_unlock_irqrestore(&rx->state_lock,flags);
				mutex_unlock(&rx->control_lock);
				return EPERM;
			}
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			hdmirx_stop_stream_locked(rx,false);
			mutex_unlock(&rx->control_lock);
			return 0;
		case HDMIRX_IOC_CEC_SET_ADDRS:
			return hdmirx_ioctl_cec_addresses(rx,value,mm);
		case HDMIRX_IOC_CEC_TRANSMIT:
			return hdmirx_ioctl_cec_transmit(rx,value,mm);
		case HDMIRX_IOC_CEC_RECEIVE:
			return hdmirx_ioctl_cec_receive(rx,value,mm);
		default:return ENOTTY;
	}
}

static const file_operations hdmirx_fops={
	.open=hdmirx_open,
	.close=hdmirx_close,
	.read=hdmirx_read_event,
	.read_user=hdmirx_read_event_user,
	.ioctl=hdmirx_ioctl,
	.poll=hdmirx_poll,
	.map=hdmirx_map,
	.get_size=hdmirx_get_size,
	.map_uncached=true,
};

static int hdmirx_stop_worker(snps_hdmirx*rx){
	int r;
	if(!rx||!rx->worker)return 0;
	__atomic_store_n(&rx->worker_stop,true,__ATOMIC_RELEASE);
	(void)task_wake(rx->worker);
	do{
		r=task_join(rx->worker,NULL);
	}while(r==EINTR);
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
	(void)wait_queue_wake_all(&rx->event_wait);
	if(rx->devfs_registered){
		r=devfs_unregister(rx->name,FILE_CHAR,makedev(HDMIRX_CHAR_MAJOR,rx->index));
		if(r&&r!=ENODEV)return r;
		rx->devfs_registered=false;
	}
	if((r=hdmirx_stop_worker(rx))!=0)return r;
	if(rx->clocks_enabled){
		hdmirx_stop_stream_locked(rx,false);
		hdmirx_hpd_control(rx,false);
		hdmirx_disable_all_interrupts(rx);
	}
	if((r=hdmirx_unregister_irqs(rx))!=0)return r;
	if(rx->capture){
		dma_free_coherent(rx->dev,rx->capture_size,rx->capture,rx->capture_dma);
		rx->capture=NULL;
		rx->capture_dma=UINT64_MAX;
		rx->capture_size=0;
	}
	if(rx->index_reserved){
		hdmirx_release_index(rx->index);
		rx->index_reserved=false;
	}
	hdmirx_put_resources(rx);
	return 0;
}

static int snps_hdmirx_probe(device*dev){
	snps_hdmirx*rx=dev?dev->data:NULL;
	struct hdmirx_edid edid={0};
	int cleanup,n,r;
	if(unlikely(!dev||!rx||!dev->res||dev->res->next||dev->res->length<0x6000U||dev->res->length>SIZE_MAX))return ENODEV;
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
	completion_init(&rx->cec_tx_done,"snps-hdmirx-cec-tx");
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
	if(n<0||(size_t)n>=sizeof(rx->name)){
		r=EOVERFLOW;
		goto fail;
	}
	__atomic_store_n(&rx->worker_stop,false,__ATOMIC_RELEASE);
	rx->worker=task_create_kernel_ex("snps-hdmirx",hdmirx_worker,rx,TASK_PRIORITY_DEFAULT,false);
	if(!rx->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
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
	r=devfs_register(
		rx->name,FILE_CHAR,makedev(HDMIRX_CHAR_MAJOR,rx->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&hdmirx_fops,rx
	);
	if(r)goto fail;
	rx->devfs_registered=true;
	dev_info(dev,"RK3588 DesignWare HDMI RX exposed as /dev/%s",rx->name);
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
	if(rx->users){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		return EBUSY;
	}
	rx->ready=false;
	rx->removing=true;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(rx->devfs_registered){
		r=devfs_unregister(rx->name,FILE_CHAR,makedev(HDMIRX_CHAR_MAJOR,rx->index));
		if(r&&r!=ENODEV){
			flags=spinlock_lock_irqsave(&rx->state_lock);
			rx->ready=true;
			rx->removing=false;
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			return r;
		}
		rx->devfs_registered=false;
	}
	(void)wait_queue_wake_all(&rx->event_wait);
	if((r=hdmirx_stop_worker(rx))!=0)return r;
	(void)mutex_lock_uninterruptible(&rx->control_lock);
	hdmirx_stop_stream_locked(rx,false);
	hdmirx_hpd_control(rx,false);
	hdmirx_disable_all_interrupts(rx);
	mutex_unlock(&rx->control_lock);
	if((r=hdmirx_unregister_irqs(rx))!=0)return r;
	if(rx->capture){
		dma_free_coherent(rx->dev,rx->capture_size,rx->capture,rx->capture_dma);
		rx->capture=NULL;
		rx->capture_dma=UINT64_MAX;
		rx->capture_size=0;
	}
	if(rx->index_reserved){
		hdmirx_release_index(rx->index);
		rx->index_reserved=false;
	}
	hdmirx_put_resources(rx);
	return 0;
}

static of_match snps_hdmirx_matches[]={
	{"rockchip,rk3588-hdmirx-ctrler",(const void*)1},
	{NULL,NULL},
};

static driver snps_hdmirx_driver={
	.id="snps-hdmirx",
	.name="Synopsys DesignWare HDMI receiver",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(snps_hdmirx),
	.of=snps_hdmirx_matches,
	.features={
		.mmio=true,
		.irq=true,
	},
	.probe=snps_hdmirx_probe,
	.remove=snps_hdmirx_remove,
};

REGISTER_DRIVER(snps_hdmirx_driver);
