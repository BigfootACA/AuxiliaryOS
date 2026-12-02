/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm downstream panel GPIO, pinctrl and command sequencing. */

#include"qcom-dsi-host.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>

#define DSI_DOWNSTREAM_COMMAND_HEADER_SIZE 7U

static int dsi_downstream_reset(qcom_dsi*d);

/* Followers observe panel power; their failure must not veto display sequencing. */
static void dsi_downstream_notify(qcom_dsi*d,bool prepared){
	int r=prepared?
		display_panel_follower_notify_prepared(&d->downstream_panel):
		display_panel_follower_notify_unpreparing(&d->downstream_panel);
	if(r)dev_warn(d->dev,"downstream panel follower notify failed: %s",strerror(r));
}

static int dsi_downstream_send_pps(qcom_dsi *d)
{
	uint8_t pps[128];
	int r;
	if (!d->downstream_dsc_valid)
		return 0;
	if (unlikely(!d->host.ops || !d->host.ops->transfer_flags))
		return ENOTSUP;
	r = display_dsc_pack_pps(&d->downstream_dsc, pps);
	if (r)
		return r;
	r = d->host.ops->transfer_flags(&d->host, d->channel, MIPI_DSI_PICTURE_PARAMETER_SET, pps,
					sizeof(pps), NULL, 0, MIPI_DSI_MSG_USE_LPM);
	return r < 0 ? -r : (r == (int)sizeof(pps) ? 0 : EIO);
}

static int dsi_downstream_command_blob(qcom_dsi*d,const char*property,const uint8_t**blob,size_t*length,unsigned*command_count){
	fdt tree;
	const uint8_t*data;
	size_t offset=0;
	unsigned count=0;
	int property_length;
	if(unlikely(!d||!property||!blob||!length||!command_count))return EINVAL;
	if(!(tree=of_node_get_fdt(&d->downstream_timing)))return ENODEV;
	data=fdt_getprop(tree,d->downstream_timing.node,property,&property_length);
	if(!data){
		*blob=NULL;
		*length=0;
		*command_count=0;
		return property_length==-FDT_ERR_NOTFOUND?0:EINVAL;
	}
	if(property_length<0)return EINVAL;
	while(offset<(size_t)property_length){
		const uint8_t*header;
		size_t payload_length;
		if((size_t)property_length-offset<DSI_DOWNSTREAM_COMMAND_HEADER_SIZE)return EPROTO;
		header=&data[offset];
		payload_length=((size_t)header[5]<<8)|header[6];
		/* Byte 3 holds message flags; later downstream batches commands with it, which sending one by one honours. */
		if(header[1]>1U||header[2]>3U)return EPROTO;
		offset+=DSI_DOWNSTREAM_COMMAND_HEADER_SIZE;
		if(payload_length>(size_t)property_length-offset)return EPROTO;
		offset+=payload_length;
		count++;
	}
	*blob=data;
	*length=(size_t)property_length;
	*command_count=count;
	return 0;
}

int dsi_downstream_parse_commands(qcom_dsi*d){
	const uint8_t*blob;
	size_t length;
	unsigned count;
	int r;
	if(unlikely(!d||!d->downstream_panel_valid))return EINVAL;
	if((r=dsi_downstream_command_blob(d,"qcom,mdss-dsi-on-command",&blob,&length,&d->downstream_on_command_count))!=0)return r;
	if((r=dsi_downstream_command_blob(d,"qcom,mdss-dsi-post-panel-on-command",&blob,&length,&count))!=0)return r;
	return dsi_downstream_command_blob(d,"qcom,mdss-dsi-off-command",&blob,&length,&d->downstream_off_command_count);
}

static int dsi_downstream_send_commands(qcom_dsi *d, const char *property,
					const char *state_property)
{
	const uint8_t *blob;
	char *state;
	size_t length;
	size_t offset = 0;
	unsigned count;
	uint32_t flags = MIPI_DSI_MSG_USE_LPM;
	bool hs_fallback = false;
	int r;
	r = dsi_downstream_command_blob(d, property, &blob, &length, &count);
	if (r || !blob)
		return r;
	state = of_read_string(&d->downstream_timing, state_property, NULL);
	if (state) {
		if (!strcmp(state, "dsi_hs_mode")) {
			flags = 0;
		} else if (strcmp(state, "dsi_lp_mode")) {
			free(state);
			return EINVAL;
		}
	}
	free(state);
	if (unlikely(!d->host.ops || !d->host.ops->transfer_flags))
		return ENOTSUP;
	while (offset < length) {
		const uint8_t *header = &blob[offset];
		size_t payload_length = ((size_t)header[5] << 8) | header[6];
		const uint8_t *payload = &header[DSI_DOWNSTREAM_COMMAND_HEADER_SIZE];

		r = d->host.ops->transfer_flags(&d->host, header[2], header[0], payload,
						payload_length, NULL, 0, flags);
		if (r != (int)payload_length && !hs_fallback && !flags &&
		    (r == -ETIMEDOUT || r == -EIO)) {
			hs_fallback = true;
			flags = MIPI_DSI_MSG_USE_LPM;
			dev_dbg(d->dev,
				 "panel command sequence restarting in LP mode after HS failure");
			r = dsi_downstream_reset(d);
			if (r)
				return r;
			r = dsi_link_lock();
			if (r)
				return r;
			if (d->dma_dirty)
				r = EBUSY;
			else
				dsi_reprogram_controller(d);
			dsi_link_unlock();
			if (r)
				return r;
			offset = 0;
			continue;
		}
		if (r != (int)payload_length)
			return r < 0 ? -r : EIO;
		if (header[4])
			msleep(header[4]);
		offset += DSI_DOWNSTREAM_COMMAND_HEADER_SIZE + payload_length;
	}
	return 0;
}

static int dsi_downstream_reset(qcom_dsi*d){
	uint32_t value;
	uint32_t delay;
	int count;
	int r;
	if(!d->panel_reset_gpio)return 0;
	count=of_count_u32(&d->downstream_panel,"qcom,mdss-dsi-reset-sequence");
	if(count==-FDT_ERR_NOTFOUND||count==ENOENT)return gpiod_direction_output(d->panel_reset_gpio,false);
	if(count<=0||count%2)return EINVAL;
	for(int i=0;i<count;i+=2){
		if(
			of_read_u32_index(&d->downstream_panel,"qcom,mdss-dsi-reset-sequence",i,&value)||
			of_read_u32_index(&d->downstream_panel,"qcom,mdss-dsi-reset-sequence",i+1,&delay)
		)return EINVAL;
		if(i==0)r=gpiod_direction_output(d->panel_reset_gpio,value!=0);
		else r=gpiod_set_value(d->panel_reset_gpio,value!=0);
		if(r)return r;
		if(delay)msleep(delay);
	}
	return 0;
}

static int dsi_downstream_set_mode(qcom_dsi*d){
	char*mode;
	bool value=false;
	if(!d->panel_mode_gpio)return 0;
	mode=of_read_string(&d->downstream_panel,"qcom,mdss-dsi-mode-sel-gpio-state",NULL);
	if(mode){
		if(!strcmp(mode,"single_port"))value=true;
		else if(strcmp(mode,"dual_port")){
			free(mode);
			return EINVAL;
		}
		free(mode);
	}
	return gpiod_direction_output(d->panel_mode_gpio,value);
}

int dsi_downstream_panel_quiesce(qcom_dsi*d){
	int r;
	if(unlikely(!d||!d->downstream||!d->downstream_active))return EINVAL;
	r=pinctrl_select_state_from_node(d->dev,&d->downstream_display,"panel_active");
	if(r&&r!=ENOENT)return r;
	if(!d->panel_reset_gpio)return 0;
	dev_dbg(d->dev,"holding panel reset low for cold start");
	if((r=gpiod_direction_output(d->panel_reset_gpio,false))!=0)return r;
	msleep(10);
	return 0;
}

/*
 * Besides panel_active and panel_suspend, a display node may name pin state
 * pairs "<switch>_enable" and "<switch>_disable" that drive a load switch
 * of a panel rail (an IOVDD GPIO). Every _enable state is selected once the
 * regulators are on, every _disable state before panel_suspend, both in
 * pinctrl-names order.
 */
static int dsi_downstream_switch_rails(qcom_dsi*d,bool on,unsigned*switched){
	const char*suffix=on?"_enable":"_disable";
	size_t suffix_length=strlen(suffix);
	fdt tree=of_node_get_fdt(&d->downstream_display);
	const char*name;
	int first=0;
	int length;
	int r;
	if(!tree)return 0;
	for(int i=0;(name=fdt_stringlist_get(tree,d->downstream_display.node,"pinctrl-names",i,&length));i++){
		if((size_t)length<=suffix_length)continue;
		if(strcmp(name+length-suffix_length,suffix))continue;
		r=pinctrl_select_state_from_node(d->dev,&d->downstream_display,name);
		if(r&&on)return r;
		if(r&&!first)first=r;
		if(!r&&switched)(*switched)++;
	}
	return first;
}

int dsi_downstream_panel_prepare(qcom_dsi*d){
	unsigned switched=0;
	int r;
	if(unlikely(!d||!d->downstream||!d->downstream_active))return EINVAL;
	if(d->downstream_panel_prepared)return 0;
	if((r=dsi_downstream_backlight_init(d))!=0)return r;
	r=pinctrl_select_state_from_node(d->dev,&d->downstream_display,"panel_active");
	if(r&&r!=ENOENT)return r;
	/* lp11-init: the rails come up only now that the host drives LP-11 */
	if((r=dsi_enable_deferred_panel_supplies(d))!=0)goto fail;
	if((r=dsi_downstream_switch_rails(d,true,&switched))!=0)goto fail;
	/* Let a switched rail rise before the reset sequence. */
	if(switched)msleep(2);
	dev_dbg(d->dev,"starting panel reset sequence");
	if((r=dsi_downstream_reset(d))!=0)goto fail;
	if((r=dsi_downstream_set_mode(d))!=0)goto fail;
	d->downstream_panel_prepared=true;
	dsi_downstream_notify(d,true);
	return 0;
fail:
	if(d->panel_mode_gpio)(void)gpiod_direction_output(d->panel_mode_gpio,false);
	if(d->panel_reset_gpio)(void)gpiod_direction_output(d->panel_reset_gpio,false);
	(void)dsi_downstream_switch_rails(d,false,NULL);
	(void)pinctrl_select_state_from_node(d->dev,&d->downstream_display,"panel_suspend");
	return r;
}

/* The firmware left the panel on and streaming: take it as it is. */
int dsi_downstream_panel_adopt(qcom_dsi*d){
	int r;
	if(unlikely(!d||!d->downstream||!d->downstream_active))return EINVAL;
	if((r=dsi_downstream_backlight_init(d))!=0)return r;
	r=pinctrl_select_state_from_node(d->dev,&d->downstream_display,"panel_active");
	if(r&&r!=ENOENT)return r;
	d->downstream_panel_prepared=d->downstream_panel_enabled=true;
	r=dsi_downstream_backlight_enable(d);
	if(!r)dsi_downstream_notify(d,true);
	return r;
}

int dsi_downstream_panel_enable(qcom_dsi*d){
	int r;
	if(unlikely(!d||!d->downstream_panel_prepared))return EINVAL;
	if(d->downstream_panel_enabled)return 0;
	if((r=dsi_downstream_send_commands(d,"qcom,mdss-dsi-on-command","qcom,mdss-dsi-on-command-state"))!=0)return r;
	if((r=dsi_downstream_send_pps(d))!=0)return r;
	d->downstream_panel_enabled=true;
	if((r=dsi_downstream_send_commands(d,"qcom,mdss-dsi-post-panel-on-command","qcom,mdss-dsi-post-on-command-state"))!=0)return r;
	dev_dbg(d->dev,"panel on commands complete, enabling backlight");
	return dsi_downstream_backlight_enable(d);
}

int dsi_downstream_panel_disable(qcom_dsi*d){
	int r;
	if(unlikely(!d))return EINVAL;
	if(!d->downstream_panel_enabled)return 0;
	d->bl_pending=false;
	if(d->bl_work_initialized)cancel_work_sync(&d->bl_work);
	if(d->backlight.registered&&(r=backlight_disable(&d->backlight))!=0)return r;
	r=dsi_downstream_send_commands(d,"qcom,mdss-dsi-off-command","qcom,mdss-dsi-off-command-state");
	if(!r)d->downstream_panel_enabled=false;
	return r;
}

int dsi_downstream_panel_unprepare(qcom_dsi*d){
	int first=0;
	int r;
	if(unlikely(!d))return EINVAL;
	if(!d->downstream_panel_prepared)return 0;
	dsi_downstream_notify(d,false);
	if(d->panel_reset_gpio&&(r=gpiod_direction_output(d->panel_reset_gpio,false))!=0)first=r;
	if(d->panel_mode_gpio&&(r=gpiod_direction_output(d->panel_mode_gpio,false))!=0&&!first)first=r;
	r=dsi_downstream_switch_rails(d,false,NULL);
	if(r&&r!=ENOENT&&!first)first=r;
	r=pinctrl_select_state_from_node(d->dev,&d->downstream_display,"panel_suspend");
	if(r&&r!=ENOENT&&!first)first=r;
	if (!first) {
		d->downstream_panel_prepared = false;
		d->downstream_panel_enabled = false;
	}
	return first;
}
