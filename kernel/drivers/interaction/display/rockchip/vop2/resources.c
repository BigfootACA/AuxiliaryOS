/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop2"
#include"rockchip-vop2.h"

bool vop2_irq(unsigned irq,void*arg){
	rockchip_vop2*vop=arg;
	uintn_t flags;
	bool handled=false;
	(void)irq;
	if(unlikely(!vop))return false;
	flags=spinlock_lock_irqsave(&vop->reg_lock);
	for(unsigned i=0;i<vop->variant->nr_vps;i++){
		uint32_t status=vop2_read(vop,VOP2_VP_INT_STATUS(i));
		if(!status)continue;
		vop2_write(vop,VOP2_VP_INT_CLR(i),status<<16|status);
		rockchip_vop2_vp*vp=&vop->vps[i];
		if((status&VOP2_INT_DSP_HOLD_VALID)&&vp->stopping){
			vp->stopped=true;
			vp->stopping=false;
			complete(&vp->hold_done);
		}
		if(status&VOP2_INT_FS_FIELD){
			if(!(vop2_read(vop,VOP2_REG_CFG_DONE)&BIT(i)))vp->frame++;
			display_crtc_handle_vblank(&vp->crtc);
		}
		if(vop->planes[i].retired)(void)queue_work(system_wq,&vop->planes[i].retire_work);
		handled=true;
	}
	spinlock_unlock_irqrestore(&vop->reg_lock,flags);
	return handled;
}

void vop2_setup_overlay(rockchip_vop2*vop){
	const rockchip_vop2_variant*v=vop->variant;
	if(v->direct_window_mux){
		for(unsigned i=0;i<v->nr_vps;i++){
			vop2_write(vop,VOP2_RK3576_OVL_LAYER_SEL(i),v->layer_sel[i]|0xfff0U);
			vop2_update(vop,v->window_base[i]+VOP2_RK3576_SMART_PORT_SEL,VOP2_GENMASK(1,0),i);
			vop2_write(vop,v->window_base[i]+VOP2_RK3576_SMART_DLY,0);
		}
		return;
	}
	if(v->soc_id==3588U){
		uint32_t layers=v->layer_sel[0]|v->layer_sel[1]<<4|v->layer_sel[2]<<8|v->layer_sel[3]<<12|0U<<16|1U<<20|4U<<24|5U<<28;
		uint32_t ports=0U|1U<<4|2U<<8|7U<<12;
		ports|=0U<<24|1U<<26|2U<<28|3U<<30;
		vop2_write(vop,VOP2_OVL_LAYER_SEL,layers);
		vop2_write(vop,VOP2_OVL_PORT_SEL,ports);
	}else{
		uint32_t layers=v->layer_sel[0]|v->layer_sel[1]<<4|v->layer_sel[2]<<8|0xfU<<12|0xfU<<16|0xfU<<20;
		uint32_t ports=0U|1U<<4|2U<<8;
		ports|=0U<<28|1U<<30|2U<<24;
		vop2_write(vop,VOP2_OVL_LAYER_SEL,layers);
		vop2_write(vop,VOP2_OVL_PORT_SEL,ports);
	}
	vop2_write(vop,VOP2_OVL_CTRL,0);
}

void vop2_put_clocks(rockchip_vop2*vop){
	if(!vop)return;
	for(unsigned i=0;i<VOP2_MAX_VPS;i++){
		rockchip_vop2_vp*vp=&vop->vps[i];
		if(vp->clock_on&&vp->dclk){
			clk_disable_unprepare(vp->dclk);
			vp->clock_on=false;
		}
		if(vp->dclk){
			clk_put(vp->dclk);
			vp->dclk=NULL;
		}
	}
	if(vop->clocks_on){
		clk_disable_unprepare(vop->hclk);
		clk_disable_unprepare(vop->aclk);
		vop->clocks_on=false;
	}
	for(unsigned i=0;i<VOP2_MAX_VPS;i++)vop2_plane_release_mappings(&vop->planes[i]);
	if(vop->hclk){
		clk_put(vop->hclk);
		vop->hclk=NULL;
	}
	if(vop->aclk){
		clk_put(vop->aclk);
		vop->aclk=NULL;
	}
}

int vop2_unregister_pipeline(rockchip_vop2*vop){
	int result=0;
	int r;
	if(unlikely(!vop))return EINVAL;
	for(unsigned i=vop->variant->nr_vps;i;i--){
		rockchip_vop2_vp*vp=&vop->vps[i-1U];
		rockchip_vop2_plane*p=&vop->planes[i-1U];
		if(vp->crtc.pipeline){
			r=display_crtc_unregister(&vp->crtc);
			if(r&&!result)result=r;
		}
		if(p->plane.pipeline){
			r=display_plane_unregister(&p->plane);
			if(r&&!result)result=r;
		}
	}
	if(vop->pipeline.initialized){
		r=display_pipeline_deinit(&vop->pipeline);
		if(r&&!result)result=r;
	}
	return result;
}

void vop2_probe_cleanup(rockchip_vop2*vop){
	if(!vop)return;
	if(vop->irq_enabled){
		irq_disable(vop->irq);
		vop->irq_enabled=false;
	}
	if(vop->irq_registered){
		(void)irq_unregister_handler(vop->irq,vop2_irq,vop);
		vop->irq_registered=false;
	}
	(void)vop2_unregister_pipeline(vop);
	vop2_put_clocks(vop);
}
