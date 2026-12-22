/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

#ifdef CONFIG_SELFTEST
static void(*hdmirx_state_lock_test_hook)(snps_hdmirx*,void*);
static void*hdmirx_state_lock_test_data;
static void(*hdmirx_worker_publish_test_hook)(snps_hdmirx*,void*);
static void*hdmirx_worker_publish_test_data;

void hdmirx_worker_publish_test_set_hook(void(*hook)(snps_hdmirx*,void*),
	void*data){
	hdmirx_worker_publish_test_hook=hook;
	hdmirx_worker_publish_test_data=data;
}
void hdmirx_state_lock_test_set_hook(void(*hook)(snps_hdmirx*,void*),
	void*data){
	hdmirx_state_lock_test_hook=hook;
	hdmirx_state_lock_test_data=data;
}
void hdmirx_state_lock_test_probe(snps_hdmirx*rx){
	if(hdmirx_state_lock_test_hook)
		hdmirx_state_lock_test_hook(rx,hdmirx_state_lock_test_data);
}
static void(*hdmirx_copy_test_hook)(snps_hdmirx*,void*);
static void*hdmirx_copy_test_data;

void hdmirx_copy_test_set_hook(void(*hook)(snps_hdmirx*,void*),
	void*data){
	hdmirx_copy_test_hook=hook;
	hdmirx_copy_test_data=data;
}
void hdmirx_copy_test_probe(snps_hdmirx*rx){
	if(hdmirx_copy_test_hook)
		hdmirx_copy_test_hook(rx,hdmirx_copy_test_data);
}
#endif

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
	hdmirx_dma_format_config(rx);
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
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

/* Process one debounced HPD sample in the receiver worker. */
int hdmirx_worker_step(snps_hdmirx*rx,bool present){
	int r=mutex_lock(&rx->control_lock);
	if(r)return r;
	uintn_t flags=spinlock_lock_irqsave(&rx->state_lock);
	bool old_present=rx->power_present;
	bool plugged=rx->plugged,locked=rx->signal_locked,dirty=rx->signal_dirty;
	rx->power_present=present;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	bool changed=false;
	if(!present){
		if(old_present||plugged){
			hdmirx_unplug_locked(rx);
			changed=true;
		}
	}else if(!plugged&&(r=hdmirx_plugin_locked(rx))!=0){
		dev_warn(rx->dev,"HDMI RX initialization failed: %s",strerror(r));
	}else if(!hdmirx_hw_signal_locked(rx)){
		if(locked)hdmirx_stop_stream_locked(rx,false);
		flags=spinlock_lock_irqsave(&rx->state_lock);
		rx->signal_locked=false;
		rx->signal_dirty=false;
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		changed=locked||dirty||!old_present;
	}else if(dirty||!locked){
		r=hdmirx_refresh_signal_locked(rx);
		changed=!r;
		if(r&&r!=ENOLCK&&r!=ERANGE)
			dev_warn(rx->dev,"failed to refresh HDMI signal: %s",strerror(r));
	}
	flags=spinlock_lock_irqsave(&rx->state_lock);
	uint64_t dma_error=rx->dma_error_latched?rx->dma_errors:0;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	media_session*session=(changed||dma_error)?rx->media_session:NULL;
	if(session)media_session_get(session);
	mutex_unlock(&rx->control_lock);
	if(session){
#ifdef CONFIG_SELFTEST
		if(hdmirx_worker_publish_test_hook)
			hdmirx_worker_publish_test_hook(rx,hdmirx_worker_publish_test_data);
#endif
		hdmirx_media_signal_change(rx,session,present,dma_error);
		media_session_put(session);
	}
	return 0;
}

int hdmirx_worker(void*argument){
	snps_hdmirx*rx=argument;
	if(unlikely(!rx))return EINVAL;
	while(!__atomic_load_n(&rx->worker_stop,__ATOMIC_ACQUIRE)){
		bool present;
		int r=hdmirx_debounce_power(rx,&present);
		if(r)dev_warn(rx->dev,"failed to sample HPD input: %s",strerror(r));
		else if(hdmirx_worker_step(rx,present))break;
		task_msleep(HDMIRX_POLL_INTERVAL_MS);
	}
	return 0;
}

int hdmirx_register_irqs(snps_hdmirx*rx){
	static const char*const names[]={"cec","hdmi","dma"};
	static const irq_handler handlers[]={NULL,hdmirx_hdmi_irq,hdmirx_dma_irq};
	static const char*const labels[]={"snps-hdmirx-cec","snps-hdmirx-hdmi",
		"snps-hdmirx-dma"};
	int r;
	for(size_t i=0;i<ARRAY_SIZE(names);i++)
		if((r=hdmirx_irq_by_name(rx,names[i],(unsigned)i))!=0)return r;
	for(size_t i=HDMIRX_IRQ_HDMI;i<ARRAY_SIZE(names);i++){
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
	for(size_t i=HDMIRX_IRQ_HDMI;i<ARRAY_SIZE(names);i++)irq_enable(rx->irqs[i]);
	return 0;
}

int hdmirx_unregister_irqs(snps_hdmirx*rx){
	static const irq_handler handlers[]={NULL,hdmirx_hdmi_irq,hdmirx_dma_irq};
	int first=0,r;
	for(size_t i=HDMIRX_IRQ_COUNT;i>HDMIRX_IRQ_HDMI;i--)if(rx->irq_registered[i-1U])
		irq_disable(rx->irqs[i-1U]);
	for(size_t i=HDMIRX_IRQ_COUNT;i>HDMIRX_IRQ_HDMI;i--)if(rx->irq_registered[i-1U]){
		r=irq_unregister_handler(rx->irqs[i-1U],handlers[i-1U],rx);
		if(!r||r==ENOENT)rx->irq_registered[i-1U]=false;
		else if(!first)first=r;
	}
	return first;
}

static void hdmirx_cec_quiet(snps_hdmirx*rx){
	/* AuxiliaryOS has no generic CEC framework yet; keep the engine quiet. */
	hdmirx_update(rx,GLOBAL_SWENABLE,CEC_ENABLE,0);
	hdmirx_update(rx,CEC_CONFIG,RX_AUTO_DRIVE_ACKNOWLEDGE,0);
	hdmirx_write(rx,CEC_ADDR,0);
	hdmirx_write(rx,CEC_TX_COUNT,0);
	hdmirx_write(rx,CEC_INT_MASK_N,0);
	hdmirx_write(rx,CEC_INT_CLEAR,UINT32_MAX);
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
	hdmirx_cec_quiet(rx);
	return 0;
}
