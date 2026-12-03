/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM DSI encoder, bridge, connector and panel-mode integration. */

#define TAG "qcom-dsi"
#include"qcom-dsi-host.h"
#include<kernel/interaction/display/display-frame.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>

static int dsi_mode_valid(qcom_dsi*d,const display_timing*mode){
	uint64_t old_bit;
	uint64_t old_byte;
	uint64_t old_pixel;
	uint64_t old_src;
	int r;
	if(
		unlikely(
			!d||!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||mode->hsync_start<mode->hdisplay||
			mode->hsync_end<mode->hsync_start||mode->htotal<mode->hsync_end||mode->vsync_start<mode->vdisplay||
			mode->vsync_end<mode->vsync_start||mode->vtotal<mode->vsync_end
		)
	)return EINVAL;
	old_bit=d->bit_rate;
	old_byte=d->byte_rate;
	old_pixel=d->pixel_rate;
	old_src=d->src_rate;
	r=dsi_calculate_rates(d,mode);
	d->bit_rate=old_bit;
	d->byte_rate=old_byte;
	d->pixel_rate=old_pixel;
	d->src_rate=old_src;
	return r;
}

static int dsi_encoder_valid(display_encoder*encoder,const display_timing*mode){
	qcom_dsi*d=encoder?encoder->private:NULL;
	return dsi_mode_valid(d,mode);
}

static int dsi_encoder_enable(display_encoder*encoder,const display_timing*mode){
	(void)mode;
	return encoder&&encoder->private?0:EINVAL;
}

static void dsi_encoder_disable(display_encoder*encoder){
	(void)encoder;
}

const display_encoder_ops qcom_dsi_encoder_ops={
	.mode_valid=dsi_encoder_valid,
	.atomic_enable=dsi_encoder_enable,
	.atomic_disable=dsi_encoder_disable,
};

static int dsi_bridge_valid(display_bridge*bridge,const display_timing*mode){
	qcom_dsi*d=bridge?bridge->private:NULL;
	return dsi_mode_valid(d,mode);
}

static int dsi_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	qcom_dsi*d=bridge?bridge->private:NULL;
	qcom_dsi*peer=NULL;
	bool mismatch;
	int r, cleanup;
	if(unlikely(!d))return EINVAL;
	if (d->panel_cleanup_pending) {
		r = dsi_bridge_cleanup(d);
		if (r)
			return r;
	}
	if(d->bonded){
		if(!d->bond_master)return EINVAL;
		if((r=dsi_resolve_bond(d,&peer))!=0){
			dev_err(d->dev,"no bonded peer host: %s",strerror(r));
			return r;
		}
		mismatch=!peer->attached||peer->lanes!=d->lanes||peer->format!=d->format||peer->mode_flags!=d->mode_flags||!!peer->dsc!=!!d->dsc;
		if(!mismatch&&d->dsc)mismatch=memcmp(peer->dsc,d->dsc,sizeof(*d->dsc))!=0;
		if(mismatch){
			dev_err(d->dev,"bonded peer host has another link format");
			return EPROBE_DEFER;
		}
	}
	r = peer ? dsi_power_on_pair(d, peer, mode) : dsi_power_on(d, mode);
	if (r)
		return r;
	d->panel=dsi_find_panel(d);
	if(d->panel&&(r=display_panel_set_timing(d->panel,mode))!=0){
		goto fail_power;
	}
	/* A link taken over from the firmware already carries a panel that is on. */
	if(d->panel&&d->adopted)r=display_panel_adopt(d->panel);
	else if(d->panel)r=display_panel_prepare(d->panel);
	if(d->panel&&r)goto fail_power;
	if(!d->panel&&d->downstream){
		r=d->adopted?dsi_downstream_panel_adopt(d):dsi_downstream_panel_prepare(d);
		if(r){
			dev_err(d->dev,"downstream panel %s failed: %s",d->adopted?"takeover":"power-up",strerror(r));
			goto fail_power;
		}
	}
	return 0;
fail_power:
	if(d->adopted&&d->dpu_bound&&!dsi_preserve_video(d)){
		cleanup=qcom_dpu_prepare_firmware(d->crtc,mode,false);
		if(cleanup)return cleanup;
	}
	cleanup = dsi_bridge_cleanup(d);
	return cleanup ? cleanup : r;
}

static int dsi_bridge_enable(display_bridge *bridge, const display_timing *mode)
{
	qcom_dsi *d = bridge ? bridge->private : NULL;
	qcom_dsi *peer = dsi_bond_peer_get(d);
	qcom_dsi *hosts[] = { d, peer };
	int r;

	(void)mode;
	if (!d)
		return EINVAL;
	r = dsi_link_lock();
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(hosts); i++) {
		qcom_dsi *host = hosts[i];

		if (!host)
			continue;
		if (!host->powered || host->dma_dirty || host->retiring) {
			dsi_link_unlock();
			return EBUSY;
		}
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(hosts); i++) {
		qcom_dsi *host = hosts[i];
		uint32_t value;

		if (!host)
			continue;
		value = dsi_read(host, DSI_CTRL) & ~(DSI_CTRL_VIDEO_MODE | DSI_CTRL_COMMAND_MODE);
		value |= (host->mode_flags & MIPI_DSI_MODE_VIDEO) ?
			DSI_CTRL_VIDEO_MODE : DSI_CTRL_COMMAND_MODE;
		dsi_write(host, DSI_CTRL, value | DSI_CTRL_ENABLE);
		host->streaming = true;
	}
	dsi_link_unlock();
	if (d->panel)
		r = display_panel_enable(d->panel);
	else if (d->downstream)
		r = dsi_downstream_panel_enable(d);
	else
		r = 0;
	if (r && !dsi_link_lock()) {
		d->panel_cleanup_pending = true;
		dsi_link_unlock();
	}
	if (!r && !dsi_link_lock()) {
		(void)display_frame_power_set(d->dev,true);
		dsi_log_ready_state(d);
		dsi_log_ready_state(peer);
		dsi_link_unlock();
	}
	return r;
}

static void dsi_bridge_command_mode(qcom_dsi *d)
{
	uint32_t value;

	if (!d || !d->powered)
		return;
	value = dsi_read(d, DSI_CTRL);
	dsi_write(d, DSI_CTRL, (value & ~DSI_CTRL_VIDEO_MODE) |
			      DSI_CTRL_ENABLE | DSI_CTRL_COMMAND_MODE);
	/* Stop the video engine before issuing commands after the DPU stops. */
	if (value & DSI_CTRL_VIDEO_MODE)
		dsi_soft_reset(d);
	d->streaming = false;
}

int dsi_bridge_stop(qcom_dsi *d)
{
	qcom_dsi *peer = dsi_bond_peer_get(d);
	int r;

	if (!d)
		return EINVAL;
	r = dsi_link_lock();
	if (r)
		return r;
	r = d->powered ? dsi_quiesce_commands(d) : 0;
	if (!r && peer && peer->powered)
		r = dsi_quiesce_commands(peer);
	if (r) {
		d->panel_cleanup_pending = true;
		dsi_link_unlock();
		return r;
	}
	dsi_bridge_command_mode(d);
	dsi_bridge_command_mode(peer);
	dsi_link_unlock();
	if (d->panel)
		r = display_panel_disable(d->panel);
	else if (d->downstream)
		r = dsi_downstream_panel_disable(d);
	else
		r = 0;
	if (r && !dsi_link_lock()) {
		d->panel_cleanup_pending = true;
		dsi_link_unlock();
	}
	if (!r)
		(void)display_frame_power_set(d->dev,false);
	return r;
}

static void dsi_bridge_disable(display_bridge *bridge)
{
	qcom_dsi *d = bridge ? bridge->private : NULL;
	int r = dsi_bridge_stop(d);

	if (r && d)
		dev_warn(d->dev, "panel disable retained: %s", strerror(r));
}

int dsi_bridge_cleanup(qcom_dsi *d)
{
	qcom_dsi *peer = dsi_bond_peer_get(d);
	int r;

	if (!d)
		return EINVAL;
	r = dsi_bridge_stop(d);
	if (r)
		return r;
	if (d->panel)
		r = display_panel_unprepare(d->panel);
	else if (d->downstream)
		r = dsi_downstream_panel_unprepare(d);
	if (dsi_link_lock())
		return r ? r : EBUSY;
	d->panel_cleanup_pending = r != 0;
	if (!r)
		d->panel = NULL;
	dsi_link_unlock();
	if (r)
		return r;
	return dsi_power_off_pair(d, peer);
}

static void dsi_bridge_post_disable(display_bridge *bridge)
{
	qcom_dsi *d = bridge ? bridge->private : NULL;
	int r = dsi_bridge_cleanup(d);

	if (r && d)
		dev_warn(d->dev, "DSI panel or power cleanup retained: %s", strerror(r));
}

static int dsi_panel_brightness(
	display_bridge*bridge,unsigned*level,unsigned*maximum,bool write
){
	qcom_dsi*d=bridge->private;
	backlight_device*backlight=d->panel?d->panel->backlight:&d->backlight;

	if(!backlight||!backlight->registered)return ENOTSUP;
	if(write)return backlight_set_brightness(backlight,*level);
	*maximum=backlight->max_brightness;
	return backlight_get_brightness(backlight,level);
}

static int dsi_panel_power(display_bridge*bridge,bool on){
	qcom_dsi*d=bridge->private;

	if(d->panel)return on?display_panel_enable(d->panel):display_panel_disable(d->panel);
	if(!d->downstream)return ENOTSUP;
	return on?dsi_downstream_panel_enable(d):dsi_downstream_panel_disable(d);
}

const display_bridge_ops qcom_dsi_bridge_ops={
	.atomic_post_flush=dsi_downstream_backlight_flush,
	.panel_brightness=dsi_panel_brightness,
	.panel_power=dsi_panel_power,
	.mode_valid=dsi_bridge_valid,
	.atomic_pre_enable=dsi_bridge_pre_enable,
	.atomic_enable=dsi_bridge_enable,
	.atomic_disable=dsi_bridge_disable,
	.atomic_post_disable=dsi_bridge_post_disable,
};

static display_connector_status dsi_connector_detect(display_connector*connector){
	qcom_dsi*d=connector?connector->private:NULL;
	of_node endpoint;
	of_node remote;
	if(!d)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	if(d->downstream)return d->downstream_active?DISPLAY_CONNECTOR_STATUS_CONNECTED:DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	if(of_graph_get_endpoint_by_id(&d->dev->of,1,0,&endpoint)||of_graph_get_remote_endpoint(&endpoint,&remote))
		return DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	return DISPLAY_CONNECTOR_STATUS_CONNECTED;
}

static int dsi_timing_property(fdt tree,int node,const char*name,uint32_t*value){
	const fdt32_t*data;
	int length;
	data=fdt_getprop(tree,node,name,&length);
	if(!data||length<4)return ENOENT;
	*value=fdt32_to_cpu(data[length>=12?1:0]);
	return 0;
}

static int dsi_parse_timing_node(fdt tree,int node,display_timing*mode){
	uint32_t clock;
	uint32_t hactive;
	uint32_t vactive;
	uint32_t hfront;
	uint32_t hback;
	uint32_t hsync;
	uint32_t vfront;
	uint32_t vback;
	uint32_t vsync;
	uint32_t active;
	if(
		dsi_timing_property(tree,node,"clock-frequency",&clock)||dsi_timing_property(tree,node,"hactive",&hactive)||
		dsi_timing_property(tree,node,"vactive",&vactive)||dsi_timing_property(tree,node,"hfront-porch",&hfront)||
		dsi_timing_property(tree,node,"hback-porch",&hback)||dsi_timing_property(tree,node,"hsync-len",&hsync)||
		dsi_timing_property(tree,node,"vfront-porch",&vfront)||dsi_timing_property(tree,node,"vback-porch",&vback)||
		dsi_timing_property(tree,node,"vsync-len",&vsync)
	)return ENOENT;
	*mode=(display_timing){
		.clock_khz=(clock+500U)/1000U,
		.hdisplay=hactive,
		.hsync_start=hactive+hfront,
		.hsync_end=hactive+hfront+hsync,
		.htotal=hactive+hfront+hsync+hback,
		.vdisplay=vactive,
		.vsync_start=vactive+vfront,
		.vsync_end=vactive+vfront+vsync,
		.vtotal=vactive+vfront+vsync+vback,
	};
	if(!dsi_timing_property(tree,node,"hsync-active",&active)&&active)mode->flags|=DISPLAY_TIMING_PHSYNC;
	else mode->flags|=DISPLAY_TIMING_NHSYNC;
	if(!dsi_timing_property(tree,node,"vsync-active",&active)&&active)mode->flags|=DISPLAY_TIMING_PVSYNC;
	else mode->flags|=DISPLAY_TIMING_NVSYNC;
	return 0;
}

static const display_timing dsi_truly_nt35597_mode={
	.id=0,
	.clock_khz=268316,
	.hdisplay=1440,
	.hsync_start=1640,
	.hsync_end=1672,
	.htotal=1736,
	.vdisplay=2560,
	.vsync_start=2568,
	.vsync_end=2569,
	.vtotal=2576,
	.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC|DISPLAY_TIMING_PREFERRED,
};

static int dsi_connector_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	qcom_dsi*d=connector?connector->private:NULL;
	display_panel*registered;
	of_node endpoint;
	of_node remote;
	of_node panel;
	fdt tree;
	int timings;
	int node;
	size_t count=0;
	if(unlikely(!d||!modes||!capacity))return EINVAL;
	if(d->downstream)return dsi_downstream_get_modes(d,modes,capacity);
	if(
		of_graph_get_endpoint_by_id(&d->dev->of,1,0,&endpoint)||of_graph_get_remote_endpoint(&endpoint,&remote)||
		of_graph_get_remote_port_parent(&endpoint,&panel)
	)return 0;
	tree=of_node_get_fdt(&panel);
	if(!tree)return 0;
	registered=display_panel_find(&panel);
	if(registered)return display_panel_get_modes(registered,modes,capacity);
	if(!fdt_node_check_compatible(tree,panel.node,"truly,nt35597-2K-display")){
		modes[0]=dsi_truly_nt35597_mode;
		return 1;
	}
	timings=fdt_subnode_offset(tree,panel.node,"display-timings");
	if(timings>=0){
		fdt_for_each_subnode(node,tree,timings){
			if(count>=capacity)break;
			if(!dsi_parse_timing_node(tree,node,&modes[count]))count++;
		}
	}else{
		node=fdt_subnode_offset(tree,panel.node,"panel-timing");
		if(node>=0&&!dsi_parse_timing_node(tree,node,&modes[0]))count=1;
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	if(count)modes[0].flags|=DISPLAY_TIMING_PREFERRED;
	return (int)count;
}

static int dsi_connector_valid(display_connector*connector,const display_timing*mode){
	qcom_dsi*d=connector?connector->private:NULL;
	return dsi_mode_valid(d,mode);
}

static int dsi_refresh_timing_valid(const display_timing*timing,void*private){
	return dsi_mode_valid(private,timing);
}

static int dsi_connector_refresh_modes(display_connector*connector,display_refresh_modes*modes){
	qcom_dsi*d=connector?connector->private:NULL;
	of_node panel,endpoint;
	if(!d||!modes)return EINVAL;
	if(d->downstream){
		if(!d->downstream_panel_valid)return ENOENT;
		panel=d->downstream_panel;
	}else{
		if(of_graph_get_endpoint_by_id(&d->dev->of,1,0,&endpoint)||
			of_graph_get_remote_port_parent(&endpoint,&panel))return ENOENT;
	}
	return display_refresh_parse(&panel,modes,dsi_refresh_timing_valid,d);
}

const display_connector_ops qcom_dsi_connector_ops={
	.detect=dsi_connector_detect,
	.get_modes=dsi_connector_get_modes,
	.mode_valid=dsi_connector_valid,
	.get_refresh_modes=dsi_connector_refresh_modes,
};
