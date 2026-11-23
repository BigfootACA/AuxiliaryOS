/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-dsi-host.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int dsi_backlight_set(backlight_device*backlight,unsigned brightness){
	qcom_dsi*d=backlight->private;
	uint8_t data[3]={0x51,0,0};
	uint32_t level;
	int r;
	if(!d->downstream_panel_enabled)return brightness?EAGAIN:0;
	level=(uint64_t)brightness*d->bl_max/backlight->max_brightness;
	if(brightness)level=MAX(level,d->bl_min);
	if(d->wled){
		if(!brightness)return backlight_disable(d->wled);
		level=(uint64_t)level*d->wled->max_brightness/d->bl_max;
		if((r=backlight_set_brightness(d->wled,level))!=0)return r;
		return backlight_enable(d->wled);
	}
	if(!d->host.ops||!d->host.ops->transfer_flags)return ENOTSUP;
	if(!brightness&&dsi_property_present(&d->downstream_panel,"qcom,mdss-dsi-bl-dcs-type-ss")){
		const uint8_t dim[]={0x53,0x20};
		r=d->host.ops->transfer_flags(&d->host,d->channel,0x15,dim,sizeof(dim),NULL,0,MIPI_DSI_MSG_USE_LPM);
		if(r!=(int)sizeof(dim))return r<0?-r:EIO;
	}
	data[1]=d->bl_big_endian?level>>8:level&0xff;
	data[2]=d->bl_big_endian?level&0xff:level>>8;
	r=d->host.ops->transfer_flags(&d->host,d->channel,MIPI_DSI_DCS_LONG_WRITE,data,sizeof(data),NULL,0,MIPI_DSI_MSG_USE_LPM);
	return r<0?-r:(r==(int)sizeof(data)?0:EIO);
}

static const backlight_ops dsi_backlight_ops={.set_brightness=dsi_backlight_set};

static void dsi_backlight_work(work_struct*work){
	qcom_dsi*d=container_of(work,qcom_dsi,bl_work);
	int r;
	if(d->bl_delay_ms)task_msleep(d->bl_delay_ms);
	r=backlight_enable(&d->backlight);
	if(r)dev_warn(d->dev,"deferred backlight enable failed: %s",strerror(r));
}

static int dsi_backlight_wled(qcom_dsi*d){
	of_node node=d->downstream_panel;
	fdt tree=of_node_get_fdt(&node);
	int found=-1,depth=0;
	for(int at=fdt_next_node(tree,-1,&depth);at>=0;at=fdt_next_node(tree,at,&depth)){
		if(fdt_stringlist_search(tree,at,"linux,default-trigger","bkl-trigger")<0)continue;
		node.node=at;
		if(!of_is_enabled(&node))continue;
		if(found>=0)return EINVAL;
		found=at;
	}
	if(found<0)return ENODEV;
	node.node=found;
	d->wled=backlight_get_by_node(&node);
	return d->wled?0:errno;
}

int dsi_downstream_backlight_init(qcom_dsi*d){
	of_node*node=&d->downstream_panel;
	uint32_t maximum=255;
	char*type;
	int r;
	if(!d->downstream_active||(d->bonded&&!d->bond_master)||d->backlight.registered)return 0;
	if(!d->bl_work_initialized){
		INIT_WORK(&d->bl_work,dsi_backlight_work);
		d->bl_work_initialized=true;
	}
	type=d->downstream_secondary?of_read_string(node,"qcom,mdss-dsi-sec-bl-pmic-control-type",NULL):NULL;
	if(!type)type=of_read_string(node,"qcom,mdss-dsi-bl-pmic-control-type",NULL);
	d->bl_big_endian=dsi_property_present(node,"qcom,mdss-dsi-bl-dcs-type-ss")||
		dsi_property_present(node,"qcom,mdss-dsi-bl-inverted-dbv");
	d->bl_dcs=(type&&!strcmp(type,"bl_ctrl_dcs"))||(!type&&d->bl_big_endian);
	if(!d->bl_dcs&&(!type||strcmp(type,"bl_ctrl_wled"))){
		free(type);
		return 0;
	}
	free(type);
	type=of_read_string(node,"qcom,bl-update-flag",NULL);
	d->bl_wait_frame=type&&!strcmp(type,"delay_until_first_frame");
	free(type);
	if((r=dsi_read_optional_u32(node,"qcom,bl-update-delay",&d->bl_delay_ms))!=0)return r;
	if(d->bl_delay_ms>1000)return ERANGE;
	d->bl_min=0;
	d->bl_max=4095;
	if((r=dsi_read_optional_u32(node,"qcom,mdss-dsi-bl-min-level",&d->bl_min))!=0)return r;
	if((r=dsi_read_optional_u32(node,"qcom,mdss-dsi-bl-max-level",&d->bl_max))!=0)return r;
	if((r=dsi_read_optional_u32(node,"qcom,mdss-brightness-max-level",&maximum))!=0)return r;
	if(!maximum||maximum>UINT16_MAX||!d->bl_max||d->bl_max>UINT16_MAX||d->bl_min>d->bl_max)return ERANGE;
	if(!d->bl_dcs&&(r=dsi_backlight_wled(d))!=0)return r;
	d->backlight=(backlight_device){
		.name=d->dev->id,.dev=d->dev,.ops=&dsi_backlight_ops,
		.type=BACKLIGHT_RAW,.private=d,
		.brightness=maximum/2U,.max_brightness=maximum,
	};
	r=backlight_panel_device_register(&d->backlight);
	if(r&&d->wled){
		backlight_put(d->wled);
		d->wled=NULL;
	}
	return r;
}

int dsi_downstream_backlight_enable(qcom_dsi*d){
	if(!d->backlight.registered)return 0;
	if(d->bl_wait_frame){d->bl_pending=true;return 0;}
	if(d->bl_delay_ms)msleep(d->bl_delay_ms);
	return backlight_enable(&d->backlight);
}

int dsi_downstream_backlight_flush(display_bridge*bridge){
	qcom_dsi*d=bridge?bridge->private:NULL;
	if(!d||!d->bl_pending||!d->downstream_panel_enabled)return 0;
	(void)schedule_work(&d->bl_work);
	d->bl_pending=false;
	return 0;
}

int dsi_downstream_backlight_release(qcom_dsi*d){
	int r;
	if(d->bl_work_initialized)cancel_work_sync(&d->bl_work);
	if(d->backlight.registered&&(r=backlight_device_unregister(&d->backlight))!=0)return r;
	if(d->wled){
		if((r=backlight_put(d->wled))!=0)return r;
		d->wled=NULL;
	}
	return 0;
}
