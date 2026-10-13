/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop"
#include"rockchip-vop.h"

static int vop_mode_valid(display_crtc*crtc,const display_timing*mode){
	rockchip_vop*vop=crtc?crtc->private:NULL;
	if(unlikely(!vop||!mode||!mode->clock_khz))RET(ERANGE);
	if(unlikely(mode->hdisplay>vop->variant->max_width||mode->vdisplay>vop->variant->max_height||mode->htotal>0x1fffU||mode->vtotal>0x1fffU))RET(ERANGE);
	if(mode->flags&DISPLAY_TIMING_INTERLACE)RET(ENOTSUP);
	return 0;
}

static int vop_config_output(rockchip_vop*vop,const display_timing*mode){
	const rockchip_vop_variant*variant=vop->variant;
	uint32_t pol=0;
	uint32_t dclk=vop->output==ROCKCHIP_DISPLAY_OUTPUT_DP?0U:1U;
	const rockchip_vop_reg*enable;
	if(mode->flags&DISPLAY_TIMING_PHSYNC)pol|=BIT(0);
	if(mode->flags&DISPLAY_TIMING_PVSYNC)pol|=BIT(1);
	if(vop->output>ROCKCHIP_DISPLAY_OUTPUT_DSI)RET(EINVAL);
	enable=&variant->output_enable[vop->output];
	if(!enable->mask&&!variant->output_pin_pol[vop->output].mask)RET(ENOTSUP);
	for(unsigned output=ROCKCHIP_DISPLAY_OUTPUT_HDMI;output<=ROCKCHIP_DISPLAY_OUTPUT_DSI;output++)
		vop_field_write(vop,&variant->output_enable[output],0);
	vop_field_write(vop,&variant->output_pin_pol[vop->output],pol);
	vop_field_write(vop,&variant->output_dclk_pol[vop->output],dclk);
	vop_field_write(vop,enable,1);
	vop_field_write(vop,&variant->standby,0);
	vop_field_write(vop,&variant->global_regdone,1);
	vop_field_write(vop,&variant->out_mode,variant->rgb10&&vop->output!=ROCKCHIP_DISPLAY_OUTPUT_DSI?0xfU:0U);
	return 0;
}

static int vop_crtc_enable(display_crtc*crtc,const display_timing*mode){
	rockchip_vop*vop=crtc?crtc->private:NULL;
	uint32_t hsync;
	uint32_t vsync;
	uint32_t hstart;
	uint32_t hend;
	uint32_t vstart;
	uint32_t vend;
	uintn_t flags;
	int r;
	if(unlikely(!vop||vop->output==ROCKCHIP_DISPLAY_OUTPUT_NONE))RET(EINVAL);
	if((r=vop_mode_valid(crtc,mode))!=0)return r;
	r=clk_set_rate(vop->dclk,(uint64_t)mode->clock_khz*1000U);
	if(r&&r!=ENOTSUP)return r;
	if(!vop->dclk_on){
		if((r=clk_prepare_enable(vop->dclk))!=0)return r;
		vop->dclk_on=true;
	}
	hsync=mode->hsync_end-mode->hsync_start;
	vsync=mode->vsync_end-mode->vsync_start;
	hstart=mode->htotal-mode->hsync_start;
	hend=hstart+mode->hdisplay;
	vstart=mode->vtotal-mode->vsync_start;
	vend=vstart+mode->vdisplay;
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	if((r=vop_config_output(vop,mode))!=0){
		spinlock_unlock_irqrestore(&vop->reg_lock,flags);
		clk_disable_unprepare(vop->dclk);
		vop->dclk_on=false;
		return r;
	}
	vop_field_write(vop,&vop->variant->htotal_pw,(uint32_t)mode->htotal<<16|hsync);
	vop_field_write(vop,&vop->variant->hact_st_end,hstart<<16|hend);
	vop_field_write(vop,&vop->variant->hpost_st_end,hstart<<16|hend);
	vop_field_write(vop,&vop->variant->vtotal_pw,(uint32_t)mode->vtotal<<16|vsync);
	vop_field_write(vop,&vop->variant->vact_st_end,vstart<<16|vend);
	vop_field_write(vop,&vop->variant->vpost_st_end,vstart<<16|vend);
	vop_field_write(vop,&vop->variant->irq.clear,vop->variant->irq.frame_start);
	vop_field_write(vop,&vop->variant->irq.enable,vop->variant->irq.frame_start);
	vop_cfg_done(vop);
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	vop->timing=*mode;
	return 0;
}

static void vop_crtc_disable(display_crtc*crtc){
	rockchip_vop*vop=crtc?crtc->private:NULL;
	uintn_t flags;
	if(!vop)return;
	vop->hold_seen=false;
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	vop_field_write(vop,&vop->variant->irq.clear,vop->variant->irq.dsp_hold);
	vop_field_write(vop,&vop->variant->irq.enable,vop->variant->irq.dsp_hold);
	vop_field_write(vop,&vop->variant->standby,1);
	vop_cfg_done(vop);
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	for(unsigned wait=0;wait<200U&&!vop->hold_seen;wait++){
		if(vop_field_read(vop,&vop->variant->irq.status)&vop->variant->irq.dsp_hold){
			vop->hold_seen=true;
			break;
		}
		usleep(1000);
	}
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	vop_field_write(vop,&vop->variant->irq.enable,0);
	vop_field_write(vop,&vop->variant->irq.clear,vop->variant->irq.clear.mask);
	for(unsigned output=ROCKCHIP_DISPLAY_OUTPUT_HDMI;output<=ROCKCHIP_DISPLAY_OUTPUT_DSI;output++)
		vop_field_write(vop,&vop->variant->output_enable[output],0);
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	vop_unmap_all(vop);
	if(vop->dclk_on){
		clk_disable_unprepare(vop->dclk);
		vop->dclk_on=false;
	}
	memzero(&vop->timing,sizeof(vop->timing));
}

static int vop_crtc_flush(display_crtc*crtc){
	rockchip_vop*vop=crtc?crtc->private:NULL;
	uintn_t flags;
	if(unlikely(!vop))RET(EINVAL);
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	vop_cfg_done(vop);
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	return 0;
}

const display_crtc_ops vop_crtc_ops={
	.mode_valid=vop_mode_valid,
	.atomic_enable=vop_crtc_enable,
	.atomic_disable=vop_crtc_disable,
	.atomic_flush=vop_crtc_flush,
};

bool vop_irq(unsigned irq,void*arg){
	rockchip_vop*vop=arg;
	uint32_t status;
	(void)irq;
	if(unlikely(!vop))return false;
	status=vop_field_read(vop,&vop->variant->irq.status);
	if(!status)return false;
	vop_field_write(vop,&vop->variant->irq.clear,status);
	if(status&vop->variant->irq.frame_start)display_crtc_handle_vblank(&vop->crtc);
	if(status&vop->variant->irq.dsp_hold)vop->hold_seen=true;
	return true;
}
