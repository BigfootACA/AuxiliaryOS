/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop2"
#include"rockchip-vop2.h"

static int vop2_mode_valid(display_crtc*crtc,const display_timing*mode){
	rockchip_vop2_vp*vp=crtc?crtc->private:NULL;
	bool invalid=!vp||!mode;
	if(!invalid)invalid=mode->clock_khz<25000U||mode->hdisplay>vp->vop->variant->max_width[vp->id];
	if(!invalid)invalid=mode->vdisplay>vp->vop->variant->max_height[vp->id]||mode->htotal>UINT16_MAX||mode->vtotal>UINT16_MAX;
	if(unlikely(invalid))RET(ERANGE);
	return 0;
}

static uint32_t vop2_polflags(const display_timing*mode){
	uint32_t flags=0;
	if(mode->flags&DISPLAY_TIMING_PHSYNC)flags|=BIT(1);
	if(mode->flags&DISPLAY_TIMING_PVSYNC)flags|=BIT(2);
	return flags;
}

static int vop2_mux_rk3568(rockchip_vop2_vp*vp,const display_timing*mode,uint64_t*clock){
	rockchip_vop2*vop=vp->vop;
	uint32_t en=vop2_read(vop,VOP2_DSP_IF_EN);
	uint32_t pol=vop2_read(vop,VOP2_DSP_IF_POL);
	uint32_t mux_mask;
	uint32_t enable;
	uint32_t pol_mask;
	unsigned mux_shift;
	unsigned pol_shift;
	switch(vp->output){
		case ROCKCHIP_DISPLAY_OUTPUT_HDMI:
			if(vp->output_port)RET(ENOTSUP);
			mux_mask=VOP2_GENMASK(11,10);
			mux_shift=10;
			enable=BIT(1);
			pol_mask=VOP2_GENMASK(7,4);
			pol_shift=4;
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_EDP:
			if(vp->output_port)RET(ENOTSUP);
			mux_mask=VOP2_GENMASK(15,14);
			mux_shift=14;
			enable=BIT(3);
			pol_mask=VOP2_GENMASK(15,12);
			pol_shift=12;
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_DSI:
			if(vp->output_port){
				mux_mask=VOP2_GENMASK(22,21);
				mux_shift=21;
				enable=BIT(20);
			}else{
				mux_mask=VOP2_GENMASK(17,16);
				mux_shift=16;
				enable=BIT(4);
			}
			pol_mask=VOP2_GENMASK(19,16);
			pol_shift=16;
			break;
		default:
			RET(ENOTSUP);
	}
	en=(en&~mux_mask)|enable|((uint32_t)vp->id<<mux_shift);
	pol=(pol&~pol_mask)|(vop2_polflags(mode)<<pol_shift)|VOP2_DSP_IF_CFG_DONE;
	vop2_write(vop,VOP2_DSP_IF_EN,en);
	vop2_write(vop,VOP2_DSP_IF_POL,pol);
	*clock=(uint64_t)mode->clock_khz*1000U;
	return 0;
}

static int vop2_mux_rk3576(rockchip_vop2_vp*vp,const display_timing*mode,uint64_t*clock){
	rockchip_vop2*vop=vp->vop;
	uint32_t reg;
	uint32_t ctrl;
	switch(vp->output){
		case ROCKCHIP_DISPLAY_OUTPUT_HDMI:
			reg=0x184U;
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_EDP:
			reg=0x188U;
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_DP:
			reg=vp->output_port?0x1a4U:0x18cU;
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_DSI:
			reg=0x180U;
			break;
		default:
			RET(ENOTSUP);
	}
	ctrl=vop2_read(vop,reg);
	ctrl&=~(BIT(21)|BIT(20)|VOP2_GENMASK(5,4)|VOP2_GENMASK(3,2));
	ctrl|=BIT(31)|BIT(1)|BIT(0)|VOP2_FIELD_PREP(VOP2_GENMASK(3,2),vp->id)|VOP2_FIELD_PREP(VOP2_GENMASK(5,4),vop2_polflags(mode));
	vop2_write(vop,reg,ctrl);
	*clock=(uint64_t)mode->clock_khz*1000U;
	return 0;
}

static int vop2_mux_rk3588(rockchip_vop2_vp*vp,const display_timing*mode,uint64_t*clock){
	rockchip_vop2*vop=vp->vop;
	uint32_t en=vop2_read(vop,VOP2_DSP_IF_EN);
	uint32_t div=vop2_read(vop,VOP2_DSP_IF_CTRL);
	uint32_t pol=vop2_read(vop,VOP2_DSP_IF_POL);
	unsigned shift;
	switch(vp->output){
		case ROCKCHIP_DISPLAY_OUTPUT_HDMI:
			shift=vp->output_port?18U:16U;
			en&=~(VOP2_GENMASK(1,0)<<shift);
			en|=BIT(vp->output_port?5U:3U)|(uint32_t)vp->id<<shift;
			div&=~(VOP2_GENMASK(2,0)<<shift);
			div|=(1U<<(shift+2U))|(2U<<shift);
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_EDP:
			shift=vp->output_port?18U:16U;
			en&=~(VOP2_GENMASK(1,0)<<shift);
			en|=BIT(vp->output_port?4U:2U)|(uint32_t)vp->id<<shift;
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_DP:
			shift=vp->output_port?14U:12U;
			en&=~(VOP2_GENMASK(1,0)<<shift);
			en|=BIT(vp->output_port?1U:0U)|(uint32_t)vp->id<<shift;
			pol&=~(VOP2_GENMASK(2,0)<<(vp->output_port?12U:8U));
			pol|=vop2_polflags(mode)<<(vp->output_port?12U:8U);
			break;
		case ROCKCHIP_DISPLAY_OUTPUT_DSI:
			if(vp->output_port){
				en&=~VOP2_GENMASK(22,21);
				en|=BIT(7)|((vp->id==1U?3U:vp->id==3U?1U:0U)<<21);
			}else{
				en&=~BIT(20);
				en|=BIT(6)|((vp->id==3U?1U:0U)<<20);
			}
			break;
		default:
			RET(ENOTSUP);
	}
	pol|=VOP2_DSP_IF_CFG_DONE;
	vop2_write(vop,VOP2_DSP_IF_EN,en);
	vop2_write(vop,VOP2_DSP_IF_CTRL,div);
	vop2_write(vop,VOP2_DSP_IF_POL,pol);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_CLK_CTRL,2U);
	*clock=(uint64_t)mode->clock_khz*1000U;
	return 0;
}

static int vop2_config_output(rockchip_vop2_vp*vp,const display_timing*mode,uint64_t*clock){
	if(vp->vop->variant->soc_id==3576U)return vop2_mux_rk3576(vp,mode,clock);
	if(vp->vop->variant->soc_id==3588U)return vop2_mux_rk3588(vp,mode,clock);
	return vop2_mux_rk3568(vp,mode,clock);
}

static int vop2_crtc_enable(display_crtc*crtc,const display_timing*mode){
	rockchip_vop2_vp*vp=crtc?crtc->private:NULL;
	rockchip_vop2*vop;
	uint32_t hsync;
	uint32_t vsync;
	uint32_t hact_start;
	uint32_t hact_end;
	uint32_t vact_start;
	uint32_t vact_end;
	uint32_t ctrl=0;
	uint32_t bg_delay;
	uint32_t bg_mix_reg;
	uint64_t clock=0;
	uintn_t flags;
	int r;
	if(unlikely(!vp||!mode||vp->output==ROCKCHIP_DISPLAY_OUTPUT_NONE))RET(EINVAL);
	if((r=vop2_mode_valid(crtc,mode))!=0)return r;
	vop=vp->vop;
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	r=vop2_config_output(vp,mode,&clock);
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	if(r)return r;
	if((r=clk_set_rate(vp->dclk,clock))!=0&&r!=ENOTSUP)return r;
	if(!vp->clock_on){
		if((r=clk_prepare_enable(vp->dclk))!=0)return r;
		vp->clock_on=true;
	}
	hsync=mode->hsync_end-mode->hsync_start;
	vsync=mode->vsync_end-mode->vsync_start;
	hact_start=mode->htotal-mode->hsync_start;
	hact_end=hact_start+mode->hdisplay;
	vact_start=mode->vtotal-mode->vsync_start;
	vact_end=vact_start+mode->vdisplay;
	bg_delay=vop->variant->bg_delay[vp->id];
	bg_mix_reg=vop->variant->direct_window_mux?VOP2_RK3576_OVL_BG_MIX(vp->id):VOP2_VP_BG_MIX_CTRL(vp->id);
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_HTOTAL_HS_END,(uint32_t)mode->htotal<<16|hsync);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_HACT_ST_END,hact_start<<16|hact_end);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_VTOTAL_VS_END,(uint32_t)mode->vtotal<<16|vsync);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_VACT_ST_END,vact_start<<16|vact_end);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_POST_DSP_HACT_INFO,hact_start<<16|hact_end);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_POST_DSP_VACT_INFO,vact_start<<16|vact_end);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_POST_SCL_FACTOR,0);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_POST_SCL_CTRL,0);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_BG,0);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_MIPI_CTRL,0);
	vop2_write(vop,bg_mix_reg,bg_delay<<24);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_PRE_SCAN_HTIMING,(bg_delay+mode->hdisplay/2U-1U)<<16|hsync);
	if(mode->flags&DISPLAY_TIMING_INTERLACE){
		uint32_t f1_start=mode->vtotal+vact_start+1U;
		uint32_t f1_end=f1_start+mode->vdisplay;
		vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_VACT_ST_END_F1,f1_start<<16|f1_end);
		vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_VS_ST_END_F1,(uint32_t)mode->vtotal<<16|(mode->vtotal+vsync));
		vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_POST_DSP_VACT_F1,f1_start<<16|f1_end);
		ctrl|=VOP2_DSP_INTERLACE|VOP2_DSP_FIELD_POL|VOP2_DSP_P2I;
	}
	vop2_write(vop,VOP2_VP_LINE_FLAG(vp->id),vact_end<<16|vact_end);
	vop2_write(vop,VOP2_VP_INT_CLR(vp->id),VOP2_INT_FS_FIELD<<16|VOP2_INT_FS_FIELD);
	vop2_write(vop,VOP2_VP_INT_EN(vp->id),VOP2_INT_FS_FIELD<<16|VOP2_INT_FS_FIELD);
	vp->stopped=false;vp->stopping=false;
	vop2_write(vop,VOP2_VP_INT_EN(vp->id),VOP2_INT_DSP_HOLD_VALID<<16);
	vop2_write(vop,VOP2_VP_INT_CLR(vp->id),VOP2_INT_DSP_HOLD_VALID<<16|VOP2_INT_DSP_HOLD_VALID);
	vop2_write(vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_CTRL,ctrl);
	vop2_cfg_done(vop,vp->id);
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	vp->timing=*mode;
	return 0;
}

static int vop2_crtc_disable(display_crtc*crtc){
	rockchip_vop2_vp*vp=crtc?crtc->private:NULL;
	uintn_t flags;
	bool stopped;
	if(!vp)return EINVAL;
	completion_reinit(&vp->hold_done);
	flags=spinlock_lock_irqsave(&vp->vop->reg_lock);
	stopped=vp->stopped;
	vp->stopping=!stopped;
	vop2_write(vp->vop,VOP2_VP_INT_CLR(vp->id),VOP2_INT_DSP_HOLD_VALID<<16|VOP2_INT_DSP_HOLD_VALID);
	vop2_write(vp->vop,VOP2_VP_INT_EN(vp->id),VOP2_INT_DSP_HOLD_VALID<<16|VOP2_INT_DSP_HOLD_VALID);
	vop2_plane_retire_locked(&vp->vop->planes[vp->id]);
	vop2_write(vp->vop,VOP2_VP_BASE(vp->id)+VOP2_VP_DSP_CTRL,VOP2_DSP_STANDBY);
	vop2_cfg_done(vp->vop,vp->id);
	if(stopped&&vp->vop->planes[vp->id].retired)
		(void)queue_work(system_wq,&vp->vop->planes[vp->id].retire_work);
	spinlock_unlock_irqrestore(&vp->vop->reg_lock,flags);
	if(vp->clock_on&&!stopped&&wait_for_completion_timeout(&vp->hold_done,100)){
		log_warn("VOP2 VP%u standby unconfirmed; retaining clock and DMA mappings",vp->id);
		return ETIMEDOUT;
	}
	flags=spinlock_lock_irqsave(&vp->vop->reg_lock);
	vop2_write(vp->vop,VOP2_VP_INT_EN(vp->id),(VOP2_INT_FS_FIELD|VOP2_INT_DSP_HOLD_VALID)<<16);
	spinlock_unlock_irqrestore(&vp->vop->reg_lock,flags);
	if(vp->clock_on){
		clk_disable_unprepare(vp->dclk);
		vp->clock_on=false;
	}
	return 0;
}

static int vop2_crtc_flush(display_crtc*crtc){
	rockchip_vop2_vp*vp=crtc?crtc->private:NULL;
	uintn_t flags;
	if(unlikely(!vp))RET(EINVAL);
	flags=spinlock_lock_irqsave(&vp->vop->reg_lock);
	vop2_cfg_done(vp->vop,vp->id);
	spinlock_unlock_irqrestore(&vp->vop->reg_lock,flags);
	return 0;
}

const display_crtc_ops vop2_crtc_ops={
	.mode_valid=vop2_mode_valid,
	.atomic_enable=vop2_crtc_enable,
	.atomic_disable_checked=vop2_crtc_disable,
	.atomic_flush=vop2_crtc_flush,
};
