/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop2"
#include"rockchip-vop2.h"
#include<kernel/core/of.h>

rockchip_vop2*active_vop2;

display_pipeline*rockchip_display_pipeline(void){
	if(active_vop2&&active_vop2->pipeline.initialized)return &active_vop2->pipeline;
	return rockchip_vop_pipeline();
}

static int vop2_remote_vp(device*encoder,uint32_t input_port,unsigned*vp_id){
	of_node endpoint;
	of_node remote;
	of_node parent;
	fdt tree;
	uint32_t id;
	int port;
	if(unlikely(!encoder||!vp_id||!active_vop2))RET(EINVAL);
	CHKRET(of_graph_get_endpoint_by_id(&encoder->of,input_port,0,&endpoint));
	CHKRET(of_graph_get_remote_endpoint(&endpoint,&remote));
	CHKRET(of_graph_get_remote_port_parent(&endpoint,&parent));
	if(
		of_node_get_fdt(&parent)!=of_node_get_fdt(&active_vop2->dev->of)||
		parent.node!=active_vop2->dev->of.node
	)RET(ENODEV);
	tree=of_node_get_fdt(&remote);
	port=of_parent_offset(tree,remote.node);
	if(port<0||fdt_getprop_u32(tree,port,"reg",0,&id)<0)RET(ENOENT);
	if(id>=active_vop2->variant->nr_vps)RET(ERANGE);
	*vp_id=id;
	return 0;
}

int rockchip_display_find_endpoint(
	device*encoder,uint32_t input_port,display_plane**plane,display_crtc**crtc,unsigned*vp_id
){
	unsigned id=0;
	int r;
	if(plane)*plane=NULL;
	if(crtc)*crtc=NULL;
	if(active_vop2){
		r=vop2_remote_vp(encoder,input_port,&id);
		if(!r){
			if(plane)*plane=&active_vop2->planes[id].plane;
			if(crtc)*crtc=&active_vop2->vps[id].crtc;
			if(vp_id)*vp_id=id;
			return 0;
		}
		if(r!=ENODEV)return r;
	}
	return rockchip_vop_find_endpoint(encoder,input_port,plane,crtc,vp_id);
}

int rockchip_display_select_output(display_crtc*crtc,rockchip_display_output_if output,unsigned port){
	if(active_vop2)for(unsigned i=0;i<active_vop2->variant->nr_vps;i++){
		rockchip_vop2_vp*vp=&active_vop2->vps[i];
		if(crtc!=&vp->crtc)continue;
		if(unlikely(output==ROCKCHIP_DISPLAY_OUTPUT_NONE||port>1U))RET(EINVAL);
		if(vp->output!=ROCKCHIP_DISPLAY_OUTPUT_NONE&&(vp->output!=output||vp->output_port!=port))RET(EBUSY);
		vp->output=output;
		vp->output_port=port;
		return 0;
	}
	return rockchip_vop_select_output(crtc,output,port);
}
