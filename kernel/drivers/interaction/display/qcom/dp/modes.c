/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

typedef struct qcom_dp_cea_mode{
	uint8_t vic;
	display_timing timing;
}qcom_dp_cea_mode;

#define DP_CEA(_vic,_clock,_ha,_hs,_he,_ht,_va,_vs,_ve,_vt,_flags) { \
	.vic=(_vic),\
	.timing={\
		.clock_khz=(_clock),\
		.hdisplay=(_ha),\
		.hsync_start=(_hs),\
		.hsync_end=(_he),\
		.htotal=(_ht),\
		.vdisplay=(_va),\
		.vsync_start=(_vs),\
		.vsync_end=(_ve),\
		.vtotal=(_vt),\
		.flags=(_flags),\
	},\
}

static const qcom_dp_cea_mode dp_cea_modes[]={
	DP_CEA(1,25175,640,656,752,800,480,490,492,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(2,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(3,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(4,74250,1280,1390,1430,1650,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(5,74250,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC|DISPLAY_TIMING_INTERLACE),
	DP_CEA(16,148500,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(17,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(18,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(19,74250,1280,1720,1760,1980,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(20,74250,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC|DISPLAY_TIMING_INTERLACE),
	DP_CEA(31,148500,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(32,74250,1920,2558,2602,2750,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(33,74250,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(34,74250,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(93,297000,3840,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(94,297000,3840,4896,4984,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(95,297000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(96,594000,3840,4896,4984,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(97,594000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(98,297000,4096,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(99,297000,4096,5064,5152,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(100,297000,4096,4184,4272,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(101,594000,4096,5064,5152,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(102,594000,4096,4184,4272,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
};

static bool dp_edid_valid(const uint8_t data[128],bool base){
	static const uint8_t header[8]={0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00};
	unsigned sum=0;
	if(base&&memcmp(data,header,sizeof(header)))return false;
	for(unsigned i=0;i<128;i++)sum+=data[i];
	return !(sum&0xffU);
}

static bool dp_timing_equal(const display_timing*a,const display_timing*b){
	return a->clock_khz==b->clock_khz&&a->hdisplay==b->hdisplay&&a->vdisplay==b->vdisplay&&a->htotal==b->htotal&&a->vtotal==b->vtotal;
}

static void dp_add_mode(display_timing*modes,size_t capacity,size_t*count,const display_timing*mode,bool preferred){
	if(!mode->clock_khz||!mode->hdisplay||!mode->vdisplay)return;
	for(size_t i=0;i<*count;i++){
		if(!dp_timing_equal(&modes[i],mode))continue;
		if(preferred)modes[i].flags|=DISPLAY_TIMING_PREFERRED;
		return;
	}
	if(*count>=capacity)return;
	modes[*count]=*mode;
	if(preferred)modes[*count].flags|=DISPLAY_TIMING_PREFERRED;
	(*count)++;
}

static bool dp_parse_dtd(const uint8_t*dtd,display_timing*mode){
	uint32_t hactive;
	uint32_t hblank;
	uint32_t vactive;
	uint32_t vblank;
	uint32_t hoff;
	uint32_t hwidth;
	uint32_t voff;
	uint32_t vwidth;
	if(!dtd[0]&&!dtd[1])return false;
	hactive=dtd[2]|(uint32_t)(dtd[4]&0xf0U)<<4;
	hblank=dtd[3]|(uint32_t)(dtd[4]&0x0fU)<<8;
	vactive=dtd[5]|(uint32_t)(dtd[7]&0xf0U)<<4;
	vblank=dtd[6]|(uint32_t)(dtd[7]&0x0fU)<<8;
	hoff=dtd[8]|(uint32_t)(dtd[11]&0xc0U)<<2;
	hwidth=dtd[9]|(uint32_t)(dtd[11]&0x30U)<<4;
	voff=(dtd[10]>>4)|(uint32_t)(dtd[11]&0x0cU)<<2;
	vwidth=(dtd[10]&0x0fU)|(uint32_t)(dtd[11]&0x03U)<<4;
	if(!hactive||!vactive||!hblank||!vblank||!hwidth||!vwidth)return false;
	*mode=(display_timing){
		.clock_khz=(uint32_t)(dtd[0]|(uint16_t)dtd[1]<<8)*10U,
		.hdisplay=hactive,
		.hsync_start=hactive+hoff,
		.hsync_end=hactive+hoff+hwidth,
		.htotal=hactive+hblank,
		.vdisplay=vactive,
		.vsync_start=vactive+voff,
		.vsync_end=vactive+voff+vwidth,
		.vtotal=vactive+vblank,
		.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC,
	};
	if((dtd[17]&0x18U)==0x18U){
		mode->flags=0;
		mode->flags|=dtd[17]&BIT(1)?DISPLAY_TIMING_PHSYNC:DISPLAY_TIMING_NHSYNC;
		mode->flags|=dtd[17]&BIT(2)?DISPLAY_TIMING_PVSYNC:DISPLAY_TIMING_NVSYNC;
	}
	if(dtd[17]&BIT(7))mode->flags|=DISPLAY_TIMING_INTERLACE;
	return true;
}

static const qcom_dp_cea_mode*dp_find_cea(unsigned vic){
	for(size_t i=0;i<ARRAY_SIZE(dp_cea_modes);i++)
		if(dp_cea_modes[i].vic==vic)return &dp_cea_modes[i];
	return NULL;
}

static void dp_parse_cta(const uint8_t data[128],display_timing*modes,size_t capacity,size_t*count){
	unsigned dtd=data[2];
	if(data[0]!=0x02U)return;
	if(!dtd)dtd=127;
	if(dtd<4||dtd>127)return;
	for(unsigned at=4;at<dtd;){
		unsigned tag=data[at]>>5;
		unsigned len=data[at]&0x1fU;
		if(at+1U+len>dtd)break;
		if(tag==2U)for(unsigned i=0;i<len;i++){
			uint8_t svd=data[at+1U+i];
			const qcom_dp_cea_mode*cea=dp_find_cea(svd&0x7fU);
			if(cea)dp_add_mode(modes,capacity,count,&cea->timing,svd&BIT(7));
		}
		at+=1U+len;
	}
	for(unsigned at=dtd;at+18U<=127U;at+=18U){
		display_timing timing;
		if(dp_parse_dtd(&data[at],&timing))dp_add_mode(modes,capacity,count,&timing,false);
	}
}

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
		dev_info(dp->dev, "DP discovery: connected %u, MST %u, probed %u",
			 dp->connected, dp->mst_only, dp->link_probed);
	if (!dp->variant->edp && !dp->connected)
		return -ENODEV;
	if (!dp->link_probed) {
		r = qcom_dp_probe_sink(dp);
		if (r)
			return -r;
	}
	return qcom_dp_read_modes(dp, dp->mst_port, modes, capacity);
}

int qcom_dp_read_modes(qcom_dp *dp, uint8_t port, display_timing *modes, size_t capacity)
{
	uint8_t data[128];
	size_t count = 0;
	int r;

	r = dp_edid_read_block(dp, port, 0, data);
	if (r && dp->diagnostics)
		dev_info(dp->dev, "DP EDID block 0: %s", strerror(r));
	if (r)
		return dp->mst_only ? -r : 0;
	if (!dp_edid_valid(data, true))
		return dp->mst_only ? -EBADMSG : 0;
	unsigned index=0;
	for(unsigned at=54;at+18U<=126U;at+=18U){
		display_timing timing;
		if(dp_parse_dtd(&data[at],&timing))dp_add_mode(modes,capacity,&count,&timing,index==0);
		index++;
	}
	unsigned extensions=MIN((unsigned)data[126],8U);
	for(unsigned block=1;block<=extensions;block++){
		if (dp_edid_read_block(dp, port, block, data) || !dp_edid_valid(data, false))
			continue;
		dp_parse_cta(data,modes,capacity,&count);
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	if (dp->diagnostics)
		dev_info(dp->dev, "DP modes: %zu, capacity %zu", count, capacity);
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
