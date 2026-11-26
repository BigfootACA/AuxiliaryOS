/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

static void(*hdmirx_capture_test_hook)(
	snps_hdmirx*rx,void*capture,dma_addr_t dma,void*data
);
static void*hdmirx_capture_test_data;
static size_t hdmirx_capture_test_size;

void hdmirx_capture_test_set_hook(
	void(*hook)(snps_hdmirx*rx,void*capture,dma_addr_t dma,void*data),void*data
){
	hdmirx_capture_test_data=data;
	hdmirx_capture_test_hook=hook;
}

void hdmirx_capture_test_set_size(size_t size){
	hdmirx_capture_test_size=size;
}

static void hdmirx_scdc_init(snps_hdmirx*rx){
	hdmirx_update(
		rx,I2C_SLAVE_CONFIG1,
		I2C_SDA_OUT_HOLD_VALUE_QST_MASK|I2C_SDA_IN_HOLD_VALUE_QST_MASK,
		FIELD_PREP(I2C_SDA_OUT_HOLD_VALUE_QST_MASK,0x80)|
		FIELD_PREP(I2C_SDA_IN_HOLD_VALUE_QST_MASK,0x15)
	);
	hdmirx_update(rx,SCDC_REGBANK_CONFIG0,SCDC_SINKVERSION_QST_MASK,FIELD_PREP(SCDC_SINKVERSION_QST_MASK,1));
}

int hdmirx_controller_init(snps_hdmirx*rx){
	int r;
	completion_reinit(&rx->timer_base_lock);
	hdmirx_clear_interrupt(rx,MAINUNIT_0_INT_CLEAR,UINT32_MAX);
	hdmirx_update(rx,MAINUNIT_0_INT_MASK_N,TIMER_BASE_LOCKED_IRQ,TIMER_BASE_LOCKED_IRQ);
	hdmirx_write(rx,GLOBAL_TIMER_REF_BASE,428571429U);
	if((r=wait_for_completion_timeout(&rx->timer_base_lock,20))!=0){
		hdmirx_update(rx,MAINUNIT_0_INT_MASK_N,TIMER_BASE_LOCKED_IRQ,0);
		return r;
	}
	hdmirx_update(
		rx,CMU_CONFIG0,
		TMDSQPCLK_STABLE_FREQ_MARGIN_MASK|AUDCLK_STABLE_FREQ_MARGIN_MASK,
		FIELD_PREP(TMDSQPCLK_STABLE_FREQ_MARGIN_MASK,2)|
		FIELD_PREP(AUDCLK_STABLE_FREQ_MARGIN_MASK,1)
	);
	hdmirx_update(rx,DESCRAND_EN_CONTROL,SCRAMB_EN_SEL_QST_MASK,FIELD_PREP(SCRAMB_EN_SEL_QST_MASK,1));
	hdmirx_update(
		rx,CED_CONFIG,
		CED_VIDDATACHECKEN_QST|CED_DATAISCHECKEN_QST|CED_GBCHECKEN_QST|
		CED_CTRLCHECKEN_QST|CED_CHLOCKMAXER_QST_MASK,
		CED_VIDDATACHECKEN_QST|CED_GBCHECKEN_QST|CED_CTRLCHECKEN_QST|
		FIELD_PREP(CED_CHLOCKMAXER_QST_MASK,0x10)
	);
	hdmirx_update(
		rx,DEFRAMER_CONFIG0,
		VS_REMAPFILTER_EN_QST|VS_FILTER_ORDER_QST_MASK,
		VS_REMAPFILTER_EN_QST|FIELD_PREP(VS_FILTER_ORDER_QST_MASK,3)
	);
	return 0;
}

int hdmirx_submodule_init(snps_hdmirx*rx){
	hdmirx_update(rx,HDCP2_CONFIG,HDCP2_SWITCH_OVR_VALUE|HDCP2_SWITCH_OVR_EN,HDCP2_SWITCH_OVR_EN);
	hdmirx_scdc_init(rx);
	return hdmirx_controller_init(rx);
}

void hdmirx_hpd_control(snps_hdmirx*rx,bool enable){
	hdmirx_update(rx,SCDC_CONFIG,HPDLOW,enable?0:HPDLOW);
	hdmirx_write(rx,CORE_CONFIG,rx->hpd_trigger_level_high?enable:!enable);
	if(!enable)msleep(100);
}

static bool hdmirx_edid_valid(const struct hdmirx_edid*edid){
	static const uint8_t header[]={0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00};
	if(unlikely(!edid||edid->blocks>HDMIRX_EDID_MAX_BLOCKS))return false;
	if(!edid->blocks)return true;
	if(edid->reserved)return false;
	if(memcmp(edid->data,header,sizeof(header))!=0)return false;
	if(edid->data[126]+1U!=edid->blocks)return false;
	for(unsigned block=0;block<edid->blocks;block++){
		uint8_t checksum=0;
		for(unsigned i=0;i<HDMIRX_EDID_BLOCK_SIZE;i++)
			checksum=(uint8_t)(checksum+
				edid->data[block*HDMIRX_EDID_BLOCK_SIZE+i]);
		if(checksum)return false;
	}
	return true;
}

static void hdmirx_write_edid_data(snps_hdmirx*rx,const uint8_t*data,unsigned blocks){
	unsigned length=blocks*HDMIRX_EDID_BLOCK_SIZE;
	hdmirx_update(
		rx,DMA_CONFIG11,
		EDID_READ_EN_MASK|EDID_WRITE_EN_MASK|EDID_SLAVE_ADDR_MASK,
		EDID_WRITE_EN_MASK|FIELD_PREP(EDID_SLAVE_ADDR_MASK,0x50)
	);
	for(unsigned i=0;i<length;i++)hdmirx_write(rx,DMA_CONFIG10,data[i]);
	hdmirx_update(rx,DMA_CONFIG11,EDID_READ_EN_MASK|EDID_WRITE_EN_MASK,0);
}

int hdmirx_set_edid_locked(snps_hdmirx*rx,const struct hdmirx_edid*edid){
	if(!hdmirx_edid_valid(edid))return EINVAL;
	hdmirx_hpd_control(rx,false);
	memzero(rx->edid,sizeof(rx->edid));
	rx->edid_blocks=edid->blocks;
	if(edid->blocks){
		memcpy(rx->edid,edid->data,edid->blocks*HDMIRX_EDID_BLOCK_SIZE);
		hdmirx_write_edid_data(rx,rx->edid,rx->edid_blocks);
		hdmirx_hpd_control(rx,true);
	}
	return 0;
}

bool hdmirx_hw_signal_locked(snps_hdmirx*rx){
	return !!(hdmirx_read(rx,MAINUNIT_STATUS)&TMDSVALID_STABLE_ST)&&
		!!(hdmirx_read(rx,DMA_STATUS10)&HDMIRX_LOCK)&&
		!!(hdmirx_read(rx,CMU_STATUS)&TMDSQPCLK_LOCKED_ST);
}

static unsigned hdmirx_color_depth(uint32_t status){
	switch(FIELD_GET(HDMIRX_COLOR_DEPTH_MASK,status)){
		case 5:return 30;
		case 6:return 36;
		case 7:return 48;
		case 4:default:return 24;
	}
}

static bool hdmirx_timing_valid(const struct hdmirx_timing*timing){
	if(!timing||timing->width<100U||timing->width>HDMIRX_MAX_WIDTH||timing->height<100U||timing->height>HDMIRX_MAX_HEIGHT)return false;
	if(!timing->hsync||timing->hsync>200U||!timing->vsync||timing->vsync>100U)return false;
	if(!timing->hfrontporch||timing->hfrontporch>3000U||!timing->hbackporch||timing->hbackporch>3000U)return false;
	if(!timing->vfrontporch||timing->vfrontporch>3000U||!timing->vbackporch||timing->vbackporch>3000U)return false;
	return timing->pixelclock_hz>=20000000ULL&&
		timing->pixelclock_hz<=600000000ULL;
}

int hdmirx_read_timing(snps_hdmirx*rx,struct hdmirx_timing*timing,unsigned*format,unsigned*depth,bool*interlaced,bool*hdmi_mode){
	uint32_t active,total,sync,back,status,tmds_freq;
	uint64_t pixelclock;
	unsigned hactive,vactive,htotal,vtotal,hsync,vsync,hback,vback;
	if(unlikely(!timing||!format||!depth||!interlaced||!hdmi_mode))
		return EINVAL;
	status=hdmirx_read(rx,DMA_STATUS11);
	*format=FIELD_GET(HDMIRX_FORMAT_MASK,status);
	if(*format>HDMIRX_PIXEL_FORMAT_YUV420)return EIO;
	*depth=hdmirx_color_depth(status);
	*interlaced=!!(FIELD_GET(HDMIRX_TYPE_MASK,status)&BIT(0));
	*hdmi_mode=!!(hdmirx_read(rx,DEFRAMER_STATUS)&OPMODE_STS_MASK);
	active=hdmirx_read(rx,DMA_STATUS2);
	total=hdmirx_read(rx,DMA_STATUS3);
	sync=hdmirx_read(rx,DMA_STATUS4);
	back=hdmirx_read(rx,DMA_STATUS5);
	hactive=active>>16;
	vactive=active&0xffffU;
	htotal=total>>16;
	vtotal=total&0xffffU;
	hsync=sync>>16;
	vsync=sync&0xffffU;
	hback=back>>16;
	vback=back&0xffffU;
	if(*format==HDMIRX_PIXEL_FORMAT_YUV420){
		htotal*=2U;
		hback*=2U;
		hsync*=2U;
	}
	if(htotal<=hactive+hsync+hback||vtotal<=vactive+vsync+vback)
		return ERANGE;
	tmds_freq=hdmirx_read(rx,CMU_TMDSQPCLK_FREQ);
	pixelclock=(uint64_t)tmds_freq*4000ULL*24ULL/(*depth?:24U);
	if(*format==HDMIRX_PIXEL_FORMAT_YUV420)pixelclock*=2U;
	*timing=(struct hdmirx_timing){
		.width=hactive,
		.height=*interlaced?vactive*2U:vactive,
		.hfrontporch=htotal-hactive-hsync-hback,
		.hsync=hsync,
		.hbackporch=hback,
		.vfrontporch=vtotal-vactive-vsync-vback,
		.vsync=vsync,
		.vbackporch=vback,
		.pixelclock_hz=pixelclock,
	};
	return hdmirx_timing_valid(timing)?0:ERANGE;
}

int hdmirx_frame_layout(
	unsigned format,const struct hdmirx_timing*timing,unsigned*stride_y,
	unsigned*stride_uv,unsigned*y_size,unsigned*uv_offset,unsigned*frame_size
){
	size_t sy,suv,ysize,uvsize=0,total;
	if(unlikely(!timing||!stride_y||!stride_uv||!y_size||!uv_offset||!frame_size))return EINVAL;
	switch(format){
		case HDMIRX_PIXEL_FORMAT_RGB888:
			sy=round_up((size_t)timing->width*3U,64U);
			suv=sy;
			ysize=sy*timing->height;
			total=ysize;
			break;
		case HDMIRX_PIXEL_FORMAT_YUV422:
			sy=round_up((size_t)timing->width,64U);
			suv=sy;
			ysize=sy*timing->height;
			uvsize=suv*timing->height;
			total=ysize+uvsize;
			break;
		case HDMIRX_PIXEL_FORMAT_YUV444:
			sy=round_up((size_t)timing->width,64U);
			suv=round_up((size_t)timing->width*2U,64U);
			ysize=sy*timing->height;
			uvsize=suv*timing->height;
			total=ysize+uvsize;
			break;
		case HDMIRX_PIXEL_FORMAT_YUV420:
			sy=round_up((size_t)timing->width,64U);
			suv=sy;
			ysize=sy*timing->height;
			uvsize=suv*((timing->height+1U)/2U);
			total=ysize+uvsize;
			break;
		default:return EINVAL;
	}
	if(sy>UINT_MAX||suv>UINT_MAX||ysize>UINT_MAX||total>UINT_MAX||total>HDMIRX_MAX_FRAME_SIZE)return EOVERFLOW;
	*stride_y=(unsigned)sy;
	*stride_uv=(unsigned)suv;
	*y_size=(unsigned)ysize;
	*uv_offset=format==HDMIRX_PIXEL_FORMAT_RGB888?0U:(unsigned)ysize;
	*frame_size=(unsigned)total;
	return 0;
}

void hdmirx_disable_all_interrupts(snps_hdmirx*rx){
	static const unsigned masks[]={
		MAINUNIT_0_INT_MASK_N,MAINUNIT_1_INT_MASK_N,MAINUNIT_2_INT_MASK_N,
		AVPUNIT_0_INT_MASK_N,AVPUNIT_1_INT_MASK_N,PKT_0_INT_MASK_N,
		PKT_1_INT_MASK_N,PKT_2_INT_MASK_N,SCDC_INT_MASK_N,CEC_INT_MASK_N,
	};
	static const unsigned clears[]={
		MAINUNIT_0_INT_CLEAR,MAINUNIT_1_INT_CLEAR,MAINUNIT_2_INT_CLEAR,
		AVPUNIT_0_INT_CLEAR,AVPUNIT_1_INT_CLEAR,PKT_0_INT_CLEAR,
		PKT_1_INT_CLEAR,PKT_2_INT_CLEAR,SCDC_INT_CLEAR,HDCP_INT_CLEAR,
		HDCP_1_INT_CLEAR,CEC_INT_CLEAR,
	};
	for(size_t i=0;i<ARRAY_SIZE(masks);i++)hdmirx_write(rx,masks[i],0);
	for(size_t i=0;i<ARRAY_SIZE(clears);i++)
		hdmirx_clear_interrupt(rx,clears[i],UINT32_MAX);
	hdmirx_write(rx,DMA_CONFIG4,0);
	hdmirx_write(rx,DMA_CONFIG5,UINT32_MAX);
}

void hdmirx_signal_interrupts(snps_hdmirx*rx,bool enable){
	uint32_t avp=CED_DYN_CNT_CH2_IRQ|CED_DYN_CNT_CH1_IRQ|CED_DYN_CNT_CH0_IRQ;
	/* DVI mode requires both main-unit clear operations twice. */
	hdmirx_clear_interrupt(rx,MAINUNIT_0_INT_CLEAR,UINT32_MAX);
	hdmirx_clear_interrupt(rx,MAINUNIT_2_INT_CLEAR,UINT32_MAX);
	hdmirx_clear_interrupt(rx,MAINUNIT_0_INT_CLEAR,UINT32_MAX);
	hdmirx_clear_interrupt(rx,MAINUNIT_2_INT_CLEAR,UINT32_MAX);
	hdmirx_clear_interrupt(rx,AVPUNIT_0_INT_CLEAR,UINT32_MAX);
	if(enable){
		hdmirx_update(
			rx,MAINUNIT_0_INT_MASK_N,
			TMDSQPCLK_OFF_CHG|TMDSQPCLK_LOCKED_CHG,
			TMDSQPCLK_OFF_CHG|TMDSQPCLK_LOCKED_CHG
		);
		hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,TMDSVALID_STABLE_CHG,TMDSVALID_STABLE_CHG);
		hdmirx_update(rx,AVPUNIT_0_INT_MASK_N,avp,avp);
	}else{
		hdmirx_write(rx,MAINUNIT_0_INT_MASK_N,0);
		hdmirx_write(rx,MAINUNIT_2_INT_MASK_N,0);
		hdmirx_write(rx,AVPUNIT_0_INT_MASK_N,0);
	}
}

void hdmirx_stop_stream_locked(snps_hdmirx*rx,bool reset_dma){
	uintn_t flags,state;
	flags=spinlock_lock_irqsave(&rx->dma_lock);
	hdmirx_update(rx,DMA_CONFIG6,HDMIRX_DMA_EN,0);
	hdmirx_update(rx,DMA_CONFIG4,HDMIRX_DMA_IRQ_MASK,0);
	hdmirx_write(rx,DMA_CONFIG5,UINT32_MAX);
	state=spinlock_lock_irqsave(&rx->state_lock);
	rx->streaming=false;
	rx->pending_valid=false;
	rx->completed_valid=false;
	rx->stream_owner=NULL;
	spinlock_unlock_irqrestore(&rx->state_lock,state);
	spinlock_unlock_irqrestore(&rx->dma_lock,flags);
	if(reset_dma&&rx->resets[0]){
		int r=reset_control_reset(rx->resets[0]);
		if(r)dev_warn(rx->dev,"failed to reset capture DMA: %s",strerror(r));
	}
	(void)wait_queue_wake_all(&rx->event_wait);
}

static hdmirx_store_format hdmirx_store_format_for(unsigned format){
	switch(format){
		case HDMIRX_PIXEL_FORMAT_YUV420:return HDMIRX_STORE_YUV420_8BIT;
		case HDMIRX_PIXEL_FORMAT_YUV422:return HDMIRX_STORE_YUV422_8BIT;
		case HDMIRX_PIXEL_FORMAT_YUV444:return HDMIRX_STORE_YUV444_8BIT;
		case HDMIRX_PIXEL_FORMAT_RGB888:default:return HDMIRX_STORE_RGB888;
	}
}

void hdmirx_dma_format_config(snps_hdmirx*rx){
	hdmirx_store_format store=hdmirx_store_format_for(rx->pixel_format);
	hdmirx_update(rx,DMA_CONFIG1,DDR_STORE_FORMAT_MASK,FIELD_PREP(DDR_STORE_FORMAT_MASK,store));
	hdmirx_update(rx,DMA_CONFIG6,RB_SWAP_EN,rx->pixel_format==HDMIRX_PIXEL_FORMAT_YUV422?0:RB_SWAP_EN);
	hdmirx_update(rx,DMA_CONFIG7,LOCK_FRAME_NUM_MASK,FIELD_PREP(LOCK_FRAME_NUM_MASK,2));
	hdmirx_update(
		rx,DMA_CONFIG1,UV_WID_MASK|Y_WID_MASK|ABANDON_EN,
		FIELD_PREP(UV_WID_MASK,1)|FIELD_PREP(Y_WID_MASK,2)|ABANDON_EN
	);
}

int hdmirx_publish_capture(snps_hdmirx*rx,void*capture,dma_addr_t dma,size_t size){
	dma_addr_t last;
	uintn_t flags;
	if(unlikely(!rx||!capture||!size))return EINVAL;
	last=dma+size-1U;
	if(dma>UINT32_MAX||last>UINT32_MAX||last<dma)return ERANGE;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	if(rx->capture){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		return EALREADY;
	}
	rx->capture=capture;
	rx->capture_dma=dma;
	rx->capture_size=size;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	return 0;
}

int hdmirx_alloc_capture(snps_hdmirx*rx){
	void*capture;
	dma_addr_t capture_dma;
	size_t capture_size=hdmirx_capture_test_size?:HDMIRX_CAPTURE_SIZE;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	if(rx->capture){
		spinlock_unlock_irqrestore(&rx->state_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	capture=dma_alloc_coherent(rx->dev,capture_size,&capture_dma);
	if(!capture)return ENOMEM;
	if(hdmirx_capture_test_hook)
		hdmirx_capture_test_hook(rx,capture,capture_dma,hdmirx_capture_test_data);
	r=hdmirx_publish_capture(rx,capture,capture_dma,capture_size);
	if(r)dma_free_coherent(rx->dev,capture_size,capture,capture_dma);
	return r==EALREADY?0:r;
}

void hdmirx_release_capture(snps_hdmirx*rx){
	void*capture;
	dma_addr_t dma;
	size_t size;
	uintn_t flags;
	if(unlikely(!rx))return;
	flags=spinlock_lock_irqsave(&rx->state_lock);
	capture=rx->capture;
	dma=rx->capture_dma;
	size=rx->capture_size;
	rx->capture=NULL;
	rx->capture_dma=UINT64_MAX;
	rx->capture_size=0;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
	if(capture)dma_free_coherent(rx->dev,size,capture,dma);
}

void hdmirx_program_buffer(snps_hdmirx*rx,unsigned index){
	dma_addr_t base=rx->capture_dma+(dma_addr_t)index*HDMIRX_MAX_FRAME_SIZE;
	hdmirx_write(rx,DMA_CONFIG2,(uint32_t)base);
	hdmirx_write(rx,DMA_CONFIG3,(uint32_t)(base+rx->uv_offset));
}

int hdmirx_start_stream_locked(snps_hdmirx*rx,hdmirx_file*owner){
	unsigned line;
	uintn_t flags,state;
	int r,fail;
	flags=spinlock_lock_irqsave(&rx->dma_lock);
	state=spinlock_lock_irqsave(&rx->state_lock);
	if(!rx->ready||rx->removing)r=ENODEV;
	else if(!rx->power_present||!rx->plugged)r=ENOLINK;
	else if(!rx->signal_locked)r=ENOLCK;
	else if(rx->streaming)r=EALREADY;
	else r=0;
	spinlock_unlock_irqrestore(&rx->state_lock,state);
	spinlock_unlock_irqrestore(&rx->dma_lock,flags);
	if(r)return r;
	if((r=hdmirx_alloc_capture(rx))!=0)return r;
	flags=spinlock_lock_irqsave(&rx->dma_lock);
	hdmirx_dma_format_config(rx);
	state=spinlock_lock_irqsave(&rx->state_lock);
	if(!rx->ready||rx->removing||!rx->power_present||!rx->plugged||
		!rx->signal_locked||rx->streaming){
		fail=rx->streaming?EALREADY:!rx->ready||rx->removing?ENODEV:
			!rx->power_present||!rx->plugged?ENOLINK:ENOLCK;
		spinlock_unlock_irqrestore(&rx->state_lock,state);
		spinlock_unlock_irqrestore(&rx->dma_lock,flags);
		return fail;
	}
	rx->active_buffer=0;
	rx->pending_buffer=1;
	rx->completed_buffer=0;
	rx->completed_valid=false;
	rx->stream_generation++;
	if(!rx->stream_generation)rx->stream_generation=1;
	rx->line_flag_count=0;
	rx->pending_valid=false;
	line=rx->interlaced?rx->timing.height/4U:rx->timing.height/2U;
	if(!line){
		spinlock_unlock_irqrestore(&rx->state_lock,state);
		spinlock_unlock_irqrestore(&rx->dma_lock,flags);
		return EINVAL;
	}
	hdmirx_program_buffer(rx,rx->active_buffer);
	hdmirx_update(rx,DMA_CONFIG7,LINE_FLAG_NUM_MASK,FIELD_PREP(LINE_FLAG_NUM_MASK,line));
	hdmirx_write(rx,DMA_CONFIG5,UINT32_MAX);
	hdmirx_write(rx,CED_DYN_CONTROL,1);
	hdmirx_update(rx,DMA_CONFIG4,HDMIRX_DMA_IRQ_MASK,HDMIRX_DMA_IRQ_MASK);
	rx->streaming=true;
	rx->stream_ever_started=true;
	rx->stream_owner=owner;
	if(owner){
		owner->last_generation=rx->stream_generation;
		owner->last_sequence=rx->sequence;
	}
	rx->dma_error_latched=false;
	spinlock_unlock_irqrestore(&rx->state_lock,state);
	hdmirx_update(rx,DMA_CONFIG6,HDMIRX_DMA_EN,HDMIRX_DMA_EN);
	spinlock_unlock_irqrestore(&rx->dma_lock,flags);
	return 0;
}
