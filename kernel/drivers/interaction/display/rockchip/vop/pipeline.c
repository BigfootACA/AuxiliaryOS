/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop"
#include"rockchip-vop.h"

display_pipeline rockchip_vop_legacy_pipeline;
rockchip_vop*rockchip_vop_instances[RK_VOP_MAX_DEVICES];
size_t rockchip_vop_instance_count;

display_pipeline*rockchip_vop_pipeline(void){
	if(rockchip_vop_instance_count&&rockchip_vop_legacy_pipeline.initialized)return &rockchip_vop_legacy_pipeline;
	return NULL;
}

int rockchip_vop_find_endpoint(
	device*encoder,uint32_t input_port,display_plane**plane,display_crtc**crtc,unsigned*vp_id
){
	of_node endpoint;
	of_node parent;
	fdt tree;
	if(plane)*plane=NULL;
	if(crtc)*crtc=NULL;
	if(unlikely(!encoder))RET(EINVAL);
	CHKRET(of_graph_get_endpoint_by_id(&encoder->of,input_port,0,&endpoint));
	CHKRET(of_graph_get_remote_port_parent(&endpoint,&parent));
	tree=of_node_get_fdt(&parent);
	for(size_t i=0;i<rockchip_vop_instance_count;i++){
		rockchip_vop*vop=rockchip_vop_instances[i];
		if(!vop||tree!=of_node_get_fdt(&vop->dev->of)||parent.node!=vop->dev->of.node)continue;
		if(plane)*plane=&vop->primary.plane;
		if(crtc)*crtc=&vop->crtc;
		if(vp_id)*vp_id=vop->pipe_id;
		return 0;
	}
	RET(ENODEV);
}

int rockchip_vop_select_output(display_crtc*crtc,rockchip_display_output_if output,unsigned port){
	rockchip_vop*vop;
	if(unlikely(!crtc))RET(EINVAL);
	vop=crtc->private;
	if(unlikely(!vop||crtc!=&vop->crtc||!vop->variant||output==ROCKCHIP_DISPLAY_OUTPUT_NONE||port>1U))RET(EINVAL);
	if(!vop->variant->output_enable[output].mask&&!vop->variant->output_pin_pol[output].mask)RET(ENOTSUP);
	if(vop->output!=ROCKCHIP_DISPLAY_OUTPUT_NONE&&(vop->output!=output||vop->output_port!=port))RET(EBUSY);
	vop->output=output;
	vop->output_port=port;
	return 0;
}

bool vop_pipeline_busy_for(rockchip_vop*vop){
	uintn_t flags;
	bool busy;
	flags=spinlock_lock_irqsave(&rockchip_vop_legacy_pipeline.lock);
	busy=vop->crtc.enabled;
	for(size_t i=0;!busy&&i<rockchip_vop_legacy_pipeline.output_count;i++)
		busy=rockchip_vop_legacy_pipeline.outputs[i]&&rockchip_vop_legacy_pipeline.outputs[i]->crtc==&vop->crtc;
	if(!busy&&rockchip_vop_instance_count==1U)
		busy=rockchip_vop_legacy_pipeline.encoder_count||rockchip_vop_legacy_pipeline.connector_count||
			rockchip_vop_legacy_pipeline.bridge_count||rockchip_vop_legacy_pipeline.output_count;
	spinlock_unlock_irqrestore(&rockchip_vop_legacy_pipeline.lock,flags);
	return busy;
}
