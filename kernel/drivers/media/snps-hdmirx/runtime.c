/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

static void(*hdmirx_state_lock_test_hook)(snps_hdmirx*rx,void*data);
static void*hdmirx_state_lock_test_data;

void hdmirx_state_lock_test_set_hook(
	void(*hook)(snps_hdmirx*rx,void*data),void*data
){
	hdmirx_state_lock_test_data=data;
	hdmirx_state_lock_test_hook=hook;
}

static int hdmirx_debounce_power(snps_hdmirx*rx,bool*present){
	unsigned asserted=0;
	int value;
	if(unlikely(!present))return EINVAL;
	for(unsigned i=0;i<10U;i++){
		usleep(1000);
		value=gpiod_get_value(rx->hpd_gpio);
		if(value<0||value>1)return EIO;
		if(value)asserted++;
	}
	*present=asserted>=7U;
	return 0;
}

static int hdmirx_plugin_locked(snps_hdmirx*rx){
	int r;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	if(rx->plugged){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if((r=hdmirx_submodule_init(rx))!=0)return r;
	hdmirx_update(rx,SCDC_CONFIG,POWERPROVIDED,POWERPROVIDED);
	if((r=hdmirx_phy_config(rx))!=0){
		hdmirx_update(rx,SCDC_CONFIG,POWERPROVIDED,0);
		hdmirx_signal_interrupts(rx,false);
		hdmirx_update(rx,PHY_CONFIG,HDMI_DISABLE|PHY_RESET|PHY_PDDQ,HDMI_DISABLE);
		hdmirx_write(rx,PHYCREG_CONFIG0,0);
		return r;
	}
	hdmirx_signal_interrupts(rx,true);
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->plugged=true;
	rx->signal_dirty=true;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	dev_debug(rx->dev,"HDMI source detected");
	return 0;
}

static void hdmirx_unplug_locked(snps_hdmirx*rx){
	bool plugged;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	plugged=rx->plugged;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(!plugged)return;
	hdmirx_stop_stream_locked(rx,true);
	hdmirx_update(rx,SCDC_CONFIG,POWERPROVIDED,0);
	hdmirx_signal_interrupts(rx,false);
	hdmirx_update(rx,PHY_CONFIG,HDMI_DISABLE|PHY_RESET|PHY_PDDQ,HDMI_DISABLE);
	hdmirx_write(rx,PHYCREG_CONFIG0,0);
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->plugged=false;
	rx->signal_locked=false;
	rx->signal_dirty=false;
	rx->hdmi_mode=false;
	rx->tmds_clk_ratio=false;
	memzero(&rx->timing,sizeof(rx->timing));
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	(void)wait_queue_wake_all(&rx->event_wait);
	dev_debug(rx->dev,"HDMI source removed");
}

static void hdmirx_toggle_polarity(snps_hdmirx*rx){
	uint32_t mask=VSYNC_TOGGLE_EN|HSYNC_TOGGLE_EN;
	uint32_t override=VPROC_VSYNC_POL_OVR_VALUE|VPROC_VSYNC_POL_OVR_EN|
		VPROC_HSYNC_POL_OVR_VALUE|VPROC_HSYNC_POL_OVR_EN;
	if(!(hdmirx_read(rx,DMA_CONFIG6)&mask)){
		hdmirx_update(rx,DMA_CONFIG6,mask,mask);
		hdmirx_update(rx,VIDEO_CONFIG2,override,VPROC_VSYNC_POL_OVR_EN|VPROC_HSYNC_POL_OVR_EN);
	}else{
		hdmirx_update(rx,DMA_CONFIG6,mask,0);
		hdmirx_update(rx,VIDEO_CONFIG2,override,0);
	}
}

static int hdmirx_read_stable_timing(
	snps_hdmirx*rx,struct hdmirx_timing*timing,unsigned*format,
	unsigned*depth,bool*interlaced,bool*hdmi_mode
){
	int r=ERANGE;
	for(unsigned retry=0;retry<=20U;retry++){
		if(!hdmirx_hw_signal_locked(rx))return ENOLCK;
		r=hdmirx_read_timing(rx,timing,format,depth,interlaced,hdmi_mode);
		if(!r)return 0;
		if(r!=ERANGE&&r!=EIO)return r;
		if(retry==9U)hdmirx_toggle_polarity(rx);
		if(retry<20U)msleep(10);
	}
	return r;
}

static int hdmirx_refresh_signal_locked(snps_hdmirx*rx){
	struct hdmirx_timing timing;
	unsigned format,depth,stride_y,stride_uv,y_size,uv_offset,frame_size;
	bool interlaced,hdmi_mode,was_streaming;
	int r;
	if(!hdmirx_hw_signal_locked(rx))return ENOLCK;
	hdmirx_write(rx,GLOBAL_SWRESET_REQUEST,DATAPATH_SWRESETREQ);
	completion_reinit(&rx->avi_packet);
	hdmirx_clear_interrupt(rx,PKT_2_INT_CLEAR,UINT32_MAX);
	hdmirx_update(rx,PKT_2_INT_MASK_N,PKTDEC_AVIIF_RCV_IRQ,PKTDEC_AVIIF_RCV_IRQ);
	r=wait_for_completion_timeout(&rx->avi_packet,300);
	if(r&&r!=ETIMEDOUT)return r;
	if(r==ETIMEDOUT)
		hdmirx_update(rx,PKT_2_INT_MASK_N,PKTDEC_AVIIF_RCV_IRQ,0);
	msleep(50);
	r=hdmirx_read_stable_timing(rx,&timing,&format,&depth,&interlaced,&hdmi_mode);
	if(r)return r;
	r=hdmirx_frame_layout(format,&timing,&stride_y,&stride_uv,&y_size,&uv_offset,&frame_size);
	if(r)return r;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	was_streaming=rx->streaming;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(was_streaming)hdmirx_stop_stream_locked(rx,false);
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->timing=timing;
	rx->pixel_format=format;
	rx->color_depth=depth;
	rx->stride_y=stride_y;
	rx->stride_uv=stride_uv;
	rx->y_size=y_size;
	rx->uv_offset=uv_offset;
	rx->frame_size=frame_size;
	rx->interlaced=interlaced;
	rx->hdmi_mode=hdmi_mode;
	rx->signal_locked=true;
	rx->signal_dirty=false;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	hdmirx_dma_format_config(rx);
	dev_debug(
		rx->dev,"locked %ux%u%s, %u-bit %s, %"FMT_U64" Hz",
		timing.width,timing.height,interlaced?"i":"p",depth,
		format==HDMIRX_PIXEL_FORMAT_RGB888?"RGB":
		format==HDMIRX_PIXEL_FORMAT_YUV422?"YUV422":
		format==HDMIRX_PIXEL_FORMAT_YUV444?"YUV444":"YUV420",
		timing.pixelclock_hz
	);
	(void)wait_queue_wake_all(&rx->event_wait);
	return 0;
}

int hdmirx_worker(void*argument){
	snps_hdmirx*rx=argument;
	bool present,old_present,plugged,locked,dirty;
	int r;
	if(unlikely(!rx))return EINVAL;
	while(!__atomic_load_n(&rx->worker_stop,__ATOMIC_ACQUIRE)){
		if((r=hdmirx_debounce_power(rx,&present))!=0){
			dev_warn(rx->dev,"failed to sample HPD input: %s",strerror(r));
			task_msleep(HDMIRX_POLL_INTERVAL_MS);
			continue;
		}
		if(mutex_lock(&rx->control_lock)!=0)break;
		uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
		old_present=rx->power_present;
		rx->power_present=present;
		plugged=rx->plugged;
		locked=rx->signal_locked;
		dirty=rx->signal_dirty;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		if(!present){
			if(old_present||plugged)hdmirx_unplug_locked(rx);
		}else{
			if(!plugged&&(r=hdmirx_plugin_locked(rx))!=0){
				dev_warn(rx->dev,"HDMI RX initialization failed: %s",strerror(r));
			}else if(!hdmirx_hw_signal_locked(rx)){
				if(locked)hdmirx_stop_stream_locked(rx,false);
				flags=spinlock_lock_irqsave(&rx->state_lock);
				rx->signal_locked=false;
				rx->signal_dirty=true;
				spinlock_unlock_irqrestore(&rx->state_lock,flags);
			}else if(dirty||!locked){
				r=hdmirx_refresh_signal_locked(rx);
				if(r&&r!=ENOLCK&&r!=ERANGE)
					dev_warn(rx->dev,"failed to refresh HDMI signal: %s",strerror(r));
			}
		}
		mutex_unlock(&rx->control_lock);
		task_msleep(HDMIRX_POLL_INTERVAL_MS);
	}
	return 0;
}

int hdmirx_register_irqs(snps_hdmirx*rx){
	static const char*const names[]={"cec","hdmi","dma"};
	static const irq_handler handlers[]={hdmirx_cec_irq,hdmirx_hdmi_irq,
		hdmirx_dma_irq};
	static const char*const labels[]={"snps-hdmirx-cec","snps-hdmirx-hdmi",
		"snps-hdmirx-dma"};
	int r;
	for(size_t i=0;i<ARRAY_SIZE(names);i++)
		if((r=hdmirx_irq_by_name(rx,names[i],(unsigned)i))!=0)return r;
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		if(rx->irq_types[i]!=IRQ_TYPE_NONE&&(r=irq_set_type(rx->irqs[i],rx->irq_types[i]))!=0){
			int cleanup=hdmirx_unregister_irqs(rx);
			return cleanup?:r;
		}
		if((r=irq_register(rx->irqs[i],handlers[i],rx,labels[i]))!=0){
			int cleanup=hdmirx_unregister_irqs(rx);
			return cleanup?:r;
		}
		rx->irq_registered[i]=true;
	}
	for(size_t i=0;i<ARRAY_SIZE(names);i++)irq_enable(rx->irqs[i]);
	return 0;
}

int hdmirx_unregister_irqs(snps_hdmirx*rx){
	static const irq_handler handlers[]={hdmirx_cec_irq,hdmirx_hdmi_irq,
		hdmirx_dma_irq};
	int first=0,r;
	for(size_t i=HDMIRX_IRQ_COUNT;i;i--)if(rx->irq_registered[i-1U])
		irq_disable(rx->irqs[i-1U]);
	for(size_t i=HDMIRX_IRQ_COUNT;i;i--)if(rx->irq_registered[i-1U]){
		r=irq_unregister_handler(rx->irqs[i-1U],handlers[i-1U],rx);
		if(!r||r==ENOENT)rx->irq_registered[i-1U]=false;
		else if(!first)first=r;
	}
	return first;
}

static void hdmirx_cec_init(snps_hdmirx*rx){
	hdmirx_update(rx,GLOBAL_SWENABLE,CEC_ENABLE,CEC_ENABLE);
	hdmirx_update(rx,CEC_CONFIG,RX_AUTO_DRIVE_ACKNOWLEDGE,RX_AUTO_DRIVE_ACKNOWLEDGE);
	rx->cec_addresses=0;
	hdmirx_write(rx,CEC_ADDR,0);
	hdmirx_write(rx,CEC_TX_COUNT,0);
	hdmirx_write(rx,CEC_INT_MASK_N,0);
	hdmirx_write(rx,CEC_INT_CLEAR,UINT32_MAX);
	hdmirx_write(rx,CEC_INT_MASK_N,HDMIRX_CEC_IRQ_MASK);
}

int hdmirx_initial_hw_setup(snps_hdmirx*rx){
	uint32_t value,grf;
	int r;
	hdmirx_disable_all_interrupts(rx);
	hdmirx_update(rx,PHY_CONFIG,PHY_RESET|PHY_PDDQ,0);
	grf=((HDMIRX_SDAIN_MSK|HDMIRX_SCLIN_MSK)<<16)|HDMIRX_SDAIN_MSK|HDMIRX_SCLIN_MSK;
	if((r=regmap_write(rx->vo1_grf,VO1_GRF_VO1_CON2,grf))!=0)return r;
	hdmirx_write(rx,PHYCREG_CONFIG0,3);
	if((r=hdmirx_phy_read(rx,HDMIPCS_FSM_CONFIG,&value))!=0){
		dev_err(rx->dev,"HDMI RX interrupt test failed; open-source TF-A is required");
		return r;
	}
	hdmirx_disable_all_interrupts(rx);
	hdmirx_cec_init(rx);
	return 0;
}

static uint32_t hdmirx_status_flags_locked(const snps_hdmirx*rx){
	uint32_t flags=0;
	if(rx->power_present)flags|=HDMIRX_STATUS_POWER_PRESENT;
	if(rx->plugged)flags|=HDMIRX_STATUS_PLUGGED;
	if(rx->signal_locked)flags|=HDMIRX_STATUS_SIGNAL_LOCKED;
	if(rx->streaming)flags|=HDMIRX_STATUS_STREAMING;
	if(rx->interlaced)flags|=HDMIRX_STATUS_INTERLACED;
	if(rx->hdmi_mode)flags|=HDMIRX_STATUS_HDMI_MODE;
	if(rx->tmds_clk_ratio)flags|=HDMIRX_STATUS_TMDS_RATIO_40;
	if(rx->dma_error_latched)flags|=HDMIRX_STATUS_DMA_ERROR;
	return flags;
}

static void hdmirx_status_snapshot(snps_hdmirx*rx,struct hdmirx_status*status){
	uintn_t flags;
	memzero(status,sizeof(*status));
	flags=spinlock_lock_irqsave(&rx->state_lock);
	status->abi_version=HDMIRX_ABI_VERSION;
	status->flags=hdmirx_status_flags_locked(rx);
	status->pixel_format=rx->pixel_format;
	status->color_depth=rx->color_depth;
	status->stride_y=rx->stride_y;
	status->stride_uv=rx->stride_uv;
	status->frame_size=rx->frame_size;
	status->buffer_count=rx->capture?HDMIRX_BUFFER_COUNT:0;
	status->sequence=rx->sequence;
	status->dropped_frames=rx->dropped_frames;
	status->dma_errors=rx->dma_errors;
	status->timing=rx->timing;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
}

int hdmirx_open(file*fo,void*data){
	snps_hdmirx*rx=data;
	hdmirx_file*opened;
	uintn_t flags;
	if(unlikely(!fo||!rx))return EINVAL;
	opened=zalloc(sizeof(*opened));
	if(unlikely(!opened))return ENOMEM;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	if(hdmirx_state_lock_test_hook)
		hdmirx_state_lock_test_hook(rx,hdmirx_state_lock_test_data);
	if(!rx->ready||rx->removing){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		free(opened);
		return ENODEV;
	}
	rx->users++;
	opened->rx=rx;
	opened->last_sequence=rx->sequence;
	opened->last_generation=rx->stream_generation;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	fo->private=opened;
	return 0;
}

int hdmirx_close(file*fo){
	hdmirx_file*opened=fo?fo->private:NULL;
	bool owner;
	uintn_t flags;
	if(!opened)return 0;
	if(opened->rx){
		uintn_t state=spinlock_lock_irqsave(&opened->rx->state_lock);
		owner=opened->rx->stream_owner==opened;
		spinlock_unlock_irqrestore(&opened->rx->state_lock,state);
		if(owner&&mutex_lock_uninterruptible(&opened->rx->control_lock)==0){
			state=spinlock_lock_irqsave(&opened->rx->state_lock);
			owner=opened->rx->stream_owner==opened;
			spinlock_unlock_irqrestore(&opened->rx->state_lock,state);
			if(owner)hdmirx_stop_stream_locked(opened->rx,false);
			mutex_unlock(&opened->rx->control_lock);
		}
		flags=spinlock_lock_irqsave(&opened->rx->state_lock);
		if(opened->rx->users)opened->rx->users--;
		else WARN_ON(true);
		spinlock_unlock_irqrestore(&opened->rx->state_lock,flags);
	}
	free(opened);
	fo->private=NULL;
	return 0;
}

static void hdmirx_sync_reader_generation(
	hdmirx_file*opened,snps_hdmirx*rx
){
	if(rx->completed_valid&&opened->last_generation!=rx->stream_generation)
		opened->last_generation=rx->stream_generation;
}

static int hdmirx_read_event_common(file*fo,mm_struct*mm,uintn_t user,void*buffer,size_t length,size_t*done){
	hdmirx_file*opened=fo?fo->private:NULL;
	snps_hdmirx*rx=opened?opened->rx:NULL;
	struct hdmirx_frame_event event;
	uintn_t flags;
	int r;
	if(unlikely(!rx||!done||(!buffer&&!mm)||(mm&&!user)))return EBADF;
	*done=0;
	if(length<sizeof(event))return EINVAL;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	while(rx->ready&&!rx->removing){
		hdmirx_sync_reader_generation(opened,rx);
		if(rx->completed_valid&&opened->last_sequence!=rx->sequence)break;
		if(!rx->streaming){
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			return EPIPE;
		}
		if(file_has_flag(fo,FILE_NONBLOCK)){
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			return EAGAIN;
		}
		r=wait_queue_wait_guarded_irqsave(&rx->event_wait,&rx->state_lock,&flags);
		if(r){
			spinlock_unlock_irqrestore(&rx->state_lock,flags);
			return r;
		}
	}
	if(!rx->ready||rx->removing){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		return ENODEV;
	}
	event=(struct hdmirx_frame_event){
		.sequence=rx->sequence,
		.timestamp_ms=rx->frame_timestamp_ms,
		.mmap_offset=(uint64_t)rx->completed_buffer*HDMIRX_MAX_FRAME_SIZE,
		.buffer_index=rx->completed_buffer,
		.frame_size=rx->frame_size,
		.y_offset=0,
		.uv_offset=rx->uv_offset,
		.flags=hdmirx_status_flags_locked(rx),
	};
	opened->last_sequence=rx->sequence;
	opened->last_generation=rx->stream_generation;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(mm){
		if(mm_copy_to_user(mm,user,&event,sizeof(event))!=0)return EFAULT;
	}else memcpy(buffer,&event,sizeof(event));
	*done=sizeof(event);
	return 0;
}

int hdmirx_read_event(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	(void)pos;
	return hdmirx_read_event_common(fo,NULL,0,buffer,length,done);
}

int hdmirx_read_event_user(file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*done){
	return hdmirx_read_event_common(fo,mm,buffer,NULL,length,done);
}

uint32_t hdmirx_poll(file*fo,poll_table*table){
	hdmirx_file*opened=fo?fo->private:NULL;
	snps_hdmirx*rx=opened?opened->rx:NULL;
	uint32_t mask=0;
	if(unlikely(!rx))return POLLNVAL;
	poll_wait_key(fo,&rx->event_wait,table,
		POLLIN|POLLRDNORM|POLLPRI|POLLERR|POLLHUP);
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	if(!rx->ready||rx->removing)mask|=POLLHUP;
	else{
		if(rx->completed_valid){
			hdmirx_sync_reader_generation(opened,rx);
			if(opened->last_sequence!=rx->sequence)
				mask|=POLLIN|POLLRDNORM;
		}
		if(rx->cec_used)mask|=POLLPRI;
		if(rx->dma_error_latched)mask|=POLLERR;
		else if(rx->stream_ever_started&&!rx->streaming)mask|=POLLHUP;
	}
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	return mask;
}

int hdmirx_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag){
	hdmirx_file*opened=fo?fo->private:NULL;
	snps_hdmirx*rx=opened?opened->rx:NULL;
	uintn_t state;
	if(unlikely(!rx||!address||offset<0||flag!=FILE_READ))return EINVAL;
	state=spinlock_lock_irqsave(&rx->state_lock);
	if(!rx->ready||rx->removing||!rx->capture){
		spinlock_unlock_irqrestore(&rx->state_lock,state);
		return ENODEV;
	}
	if((size_t)offset>rx->capture_size||length>rx->capture_size-(size_t)offset){
		spinlock_unlock_irqrestore(&rx->state_lock,state);
		return EINVAL;
	}
	*address=(uintptr_t)rx->capture+(size_t)offset;
	spinlock_unlock_irqrestore(&rx->state_lock,state);
	return 0;
}

int hdmirx_get_size(file*fo,size_t*size){
	hdmirx_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!opened->rx||!size))return EBADF;
	*size=HDMIRX_CAPTURE_SIZE;
	return 0;
}

int hdmirx_ioctl_get_status(snps_hdmirx*rx,uint64_t value,mm_struct*mm){
	struct hdmirx_status status;
	if(unlikely(!mm||!value))return EFAULT;
	hdmirx_status_snapshot(rx,&status);
	return mm_copy_to_user(mm,(uintn_t)value,&status,sizeof(status))?EFAULT:0;
}

int hdmirx_ioctl_get_edid(snps_hdmirx*rx,uint64_t value,mm_struct*mm){
	struct hdmirx_edid edid={0};
	int r;
	if(unlikely(!mm||!value))return EFAULT;
	if((r=mutex_lock(&rx->control_lock))!=0)return r;
	edid.blocks=rx->edid_blocks;
	memcpy(edid.data,rx->edid,rx->edid_blocks*HDMIRX_EDID_BLOCK_SIZE);
	mutex_unlock(&rx->control_lock);
	return mm_copy_to_user(mm,(uintn_t)value,&edid,sizeof(edid))?EFAULT:0;
}
