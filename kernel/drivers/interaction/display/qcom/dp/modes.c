/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

static int dp_edid_read_block(qcom_dp *dp, uint8_t port, unsigned int block,
			      uint8_t data[128])
{
	uint8_t segment=(uint8_t)(block/2U);
	uint8_t base=(uint8_t)((block&1U)*128U);
	int r;
	if (dp->mst_only)
		return display_dp_mst_read_edid(&dp->mst, port, block, data);
	for(unsigned at=0;at<128U;at+=16U){
		uint8_t offset=(uint8_t)(base+at);
		uint8_t request=DISPLAY_DP_AUX_I2C_READ;
		if(block>=2U){
			r=display_dp_aux_transfer(&dp->aux,DISPLAY_DP_AUX_I2C_WRITE|DP_AUX_I2C_MOT,0x30,&segment,1);
			if(r!=1)return r<0?-r:EIO;
		}
		r=display_dp_aux_transfer(&dp->aux,DISPLAY_DP_AUX_I2C_WRITE|DP_AUX_I2C_MOT,0x50,&offset,1);
		if(r!=1)return r<0?-r:EIO;
		if(at+16U<128U)request|=DP_AUX_I2C_MOT;
		r=display_dp_aux_transfer(&dp->aux,request,0x50,&data[at],16);
		if(r!=16)return r<0?-r:EIO;
	}
	return 0;
}

int qcom_dp_probe_sink(qcom_dp*dp){
	int r;
	if((r=display_dp_link_probe(&dp->aux,&dp->sink))!=0)return r<0?-r:r;
	if((r=display_dp_dpcd_read(&dp->aux,0,dp->dpcd,sizeof(dp->dpcd)))!=0)return r<0?-r:r;
	dp->sink.max_lanes=MIN(dp->sink.max_lanes,4U);
	dp->sink.max_rate_khz=MIN(dp->sink.max_rate_khz,dp->source_max_rate_khz);
	r = qcom_dp_mst_probe(dp);
	if (r)
		return r;
	if (dp->mst_only) {
		char key[DISPLAY_RECORD_CONNECTOR_KEY_MAX];

		r = qcom_dp_mst_connector_key(dp, dp->mst_port, key, sizeof(key));
		if (r)
			return r;
		r = display_device_set_identity(&dp->output.display, key,
						DISPLAY_ENDPOINT_ROLE_EXTERNAL,
						DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
		if (r)
			return r;
	}
	dp->link_probed=true;
	return 0;
}

int qcom_dp_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	qcom_dp*dp=connector?connector->private:NULL;
	int r;
	if (unlikely(!dp || !modes || !capacity))
		return -EINVAL;
	dp->connected = qcom_dp_events_connected(dp);
	if (dp->diagnostics)
		dev_dbg(dp->dev, "DP discovery: connected %u, MST %u, probed %u",
			 dp->connected, dp->mst_only, dp->link_probed);
	if (!dp->variant->edp && !dp->connected)
		return -ENODEV;
	if (!dp->link_probed) {
		r = qcom_dp_probe_sink(dp);
		if (r)
			return -r;
	}
	return qcom_dp_read_modes(dp, dp->mst_port, connector, modes, capacity);
}

int qcom_dp_read_modes(qcom_dp *dp, uint8_t port, display_connector *connector,
		       display_timing *modes, size_t capacity)
{
	uint8_t data[128];
	size_t count = 0;
	int r;

	r = dp_edid_read_block(dp, port, 0, data);
	if (r && dp->diagnostics)
		dev_dbg(dp->dev, "DP EDID block 0: %s", strerror(r));
	if (r)
		return dp->mst_only ? -r : 0;
	if(connector&&display_edid_is_television(data))connector->tv_sink=true;
	r=display_edid_append_timings(data,true,modes,capacity,&count);
	if (r&&r!=ENOSPC)
		return dp->mst_only ? -EBADMSG : 0;
	unsigned extensions=MIN((unsigned)data[126],8U);
	for(unsigned block=1;block<=extensions;block++){
		if (dp_edid_read_block(dp, port, block, data))continue;
		if(connector&&display_edid_is_television(data))connector->tv_sink=true;
		(void)display_edid_append_timings(data,false,modes,capacity,&count);
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	if (dp->diagnostics)
		dev_dbg(dp->dev, "DP modes: %zu, capacity %zu", count, capacity);
	if (dp->mst_only && !count)
		return -ENOTSUP;
	return (int)count;
}

static display_connector_status dp_connector_detect(display_connector*connector){
	qcom_dp*dp=connector?connector->private:NULL;
	uint32_t status;
	if(!dp)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	if(dp->variant->edp)return DISPLAY_CONNECTOR_STATUS_CONNECTED;
	if (dp->virtual_hpd) {
		dp->connected = qcom_dp_events_connected(dp);
		return dp->connected ? DISPLAY_CONNECTOR_STATUS_CONNECTED :
			DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	}
	status=qcom_dp_aux_read(dp,REG_DP_HPD_INT_STATUS);
	dp->connected=(status&DP_HPD_STATE_MASK)==DP_HPD_STATE_CONNECTED;
	return dp->connected?DISPLAY_CONNECTOR_STATUS_CONNECTED:DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
}

static int dp_connector_mode_valid(display_connector*connector,const display_timing*mode){
	qcom_dp*dp=connector?connector->private:NULL;
	return qcom_dp_mode_valid(dp,mode);
}

const display_connector_ops qcom_dp_connector_ops={
	.detect=dp_connector_detect,
	.get_modes=qcom_dp_get_modes,
	.mode_valid=dp_connector_mode_valid,
};
