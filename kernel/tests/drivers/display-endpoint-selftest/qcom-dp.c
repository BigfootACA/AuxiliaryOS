/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-endpoint-test"
#include"display-endpoint-fixture.h"
#include<kernel/interaction/display/display-edid.h>
#include"../../../drivers/interaction/display/qcom/dp/qcom-dp.h"

static uint8_t qcom_dp_edid[2*DISPLAY_EDID_BLOCK_SIZE];
static size_t qcom_dp_edid_offset;

static void qcom_dp_edid_checksum(uint8_t*block){
	uint8_t sum=0;
	block[DISPLAY_EDID_BLOCK_SIZE-1]=0;
	for(size_t i=0;i<DISPLAY_EDID_BLOCK_SIZE;i++)sum+=block[i];
	block[DISPLAY_EDID_BLOCK_SIZE-1]=(uint8_t)-sum;
}

static void qcom_dp_edid_dtd(
	uint8_t*d,uint16_t clock_10khz,uint16_t hactive,uint16_t hblank,
	uint16_t vactive,uint16_t vblank,uint8_t hoff,uint8_t hwidth,
	uint8_t voff,uint8_t vwidth,uint8_t flags
){
	d[0]=(uint8_t)clock_10khz;
	d[1]=(uint8_t)(clock_10khz>>8);
	d[2]=(uint8_t)hactive;
	d[3]=(uint8_t)hblank;
	d[4]=(uint8_t)((hactive>>8)<<4|(hblank>>8));
	d[5]=(uint8_t)vactive;
	d[6]=(uint8_t)vblank;
	d[7]=(uint8_t)((vactive>>8)<<4|(vblank>>8));
	d[8]=hoff;
	d[9]=hwidth;
	d[10]=(uint8_t)(voff<<4|(vwidth&0xfU));
	d[11]=(uint8_t)(((hoff>>2)&0xc0U)|((hwidth>>4)&0x30U)|
		((voff>>2)&0x0cU)|((vwidth>>4)&0x03U));
	d[17]=flags;
}

static void qcom_dp_edid_build(bool television){
	static const uint8_t header[8]={0,255,255,255,255,255,255,0};
	uint8_t*base=qcom_dp_edid;
	uint8_t*extension=qcom_dp_edid+DISPLAY_EDID_BLOCK_SIZE;
	memzero(qcom_dp_edid,sizeof(qcom_dp_edid));
	memcpy(base,header,sizeof(header));
	base[18]=1;
	base[19]=4;
	base[126]=1;
	qcom_dp_edid_dtd(base+54,2517,640,160,480,45,16,96,10,2,0x18);
	qcom_dp_edid_checksum(base);
	extension[0]=0x70;
	extension[1]=0x20;
	extension[2]=0;
	extension[3]=television?3:4;
	extension[4]=0;
	extension[5]=(uint8_t)-(extension[1]+extension[3]);
	qcom_dp_edid_checksum(extension);
}

static int qcom_dp_edid_aux_transfer(
	display_dp_aux*aux,uint8_t request,uint32_t address,
	void*buffer,size_t size
){
	uint8_t*bytes=buffer;
	(void)aux;
	if(request&DISPLAY_DP_AUX_I2C_READ){
		if(address!=0x50||qcom_dp_edid_offset+size>sizeof(qcom_dp_edid))
			return -EIO;
		memcpy(bytes,qcom_dp_edid+qcom_dp_edid_offset,size);
		qcom_dp_edid_offset+=size;
		return (int)size;
	}
	if(address==0x50&&size==1U){
		qcom_dp_edid_offset=bytes[0];
		return 1;
	}
	return -EIO;
}

static const display_dp_aux_ops qcom_dp_edid_aux_ops={
	.transfer=qcom_dp_edid_aux_transfer,
};

void display_endpoint_test_qcom_dp_edid(void){
	static qcom_dp dp;
	device dev={.id="qcom-dp-edid-test"};
	display_connector connector={0};
	display_timing modes[32]={0};
	int r;
	memzero(&dp,sizeof(dp));
	dp.mst_only=false;
	dp.aux=(display_dp_aux){
		.dev=&dev,
		.name="qcom-dp-edid-test",
		.ops=&qcom_dp_edid_aux_ops,
	};
	if(!display_endpoint_test_check(
		!display_dp_aux_register(&dp.aux),
		"register the Qualcomm DP EDID test bus"
	))return;
	qcom_dp_edid_build(false);
	qcom_dp_edid_offset=0;
	r=qcom_dp_read_modes(&dp,0,&connector,modes,ARRAY_SIZE(modes));
	display_endpoint_test_check(r>0&&!connector.tv_sink,
		"Qualcomm DP reads non-TV EDID without declaring a TV sink");
	qcom_dp_edid_build(true);
	qcom_dp_edid_offset=0;
	memzero(modes,sizeof(modes));
	connector.tv_sink=false;
	r=qcom_dp_read_modes(&dp,0,&connector,modes,ARRAY_SIZE(modes));
	display_endpoint_test_check(r>0&&connector.tv_sink,
		"Qualcomm DP reads a DisplayID TV declaration from EDID");
	display_endpoint_test_check(!display_dp_aux_unregister(&dp.aux),
		"release the Qualcomm DP EDID test bus");
}
