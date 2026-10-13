/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synopsys DesignWare HDMI QP transmitter core.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include"dw-hdmi-qp-internal.h"

typedef struct qp_cea_mode{
	uint8_t vic;
	display_timing timing;
}qp_cea_mode;

#define QP_CEA(_vic,_clock,_ha,_hs,_he,_ht,_va,_vs,_ve,_vt,_flags) \
	{(_vic),{ \
		.clock_khz=(_clock), \
		.hdisplay=(_ha), \
		.hsync_start=(_hs), \
		.hsync_end=(_he), \
		.htotal=(_ht), \
		.vdisplay=(_va), \
		.vsync_start=(_vs), \
		.vsync_end=(_ve), \
		.vtotal=(_vt), \
		.flags=(_flags), \
	}}

static const qp_cea_mode qp_cea_modes[]={
	QP_CEA(1,25175,640,656,752,800,480,490,492,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	QP_CEA(2,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	QP_CEA(3,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	QP_CEA(4,74250,1280,1390,1430,1650,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(5,74250,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC|DISPLAY_TIMING_INTERLACE),
	QP_CEA(16,148500,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(17,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	QP_CEA(18,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	QP_CEA(19,74250,1280,1720,1760,1980,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(20,74250,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC|DISPLAY_TIMING_INTERLACE),
	QP_CEA(31,148500,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(32,74250,1920,2558,2602,2750,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(33,74250,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(34,74250,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(93,297000,3840,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(94,297000,3840,4896,4984,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(95,297000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(96,594000,3840,4896,4984,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(97,594000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(98,297000,4096,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(99,297000,4096,5064,5152,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(100,297000,4096,4184,4272,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(101,594000,4096,5064,5152,5280,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	QP_CEA(102,594000,4096,4184,4272,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
};

uint32_t qp_read(dw_hdmi_qp*hdmi,unsigned reg){
	return mmio_read32(hdmi->base+reg);
}

void qp_write(dw_hdmi_qp*hdmi,unsigned reg,uint32_t value){
	mmio_write32(hdmi->base+reg,value);
}

void qp_mod(dw_hdmi_qp*hdmi,unsigned reg,uint32_t mask,uint32_t value){
	qp_write(hdmi,reg,(qp_read(hdmi,reg)&~mask)|(value&mask));
}

static int qp_i2c_wait(dw_hdmi_qp*hdmi){
	uint32_t status;
	for(unsigned timeout=10000;timeout;timeout--){
		status=hdmi->i2c_status|qp_read(hdmi,QP_MAINUNIT_1_INT_STATUS);
		if(status&(QP_I2CM_OP_DONE_IRQ|QP_I2CM_NACK_RCVD_IRQ)){
			qp_write(hdmi,QP_MAINUNIT_1_INT_CLEAR,status&QP_I2CM_IRQS);
			hdmi->i2c_status=0;
			return status&QP_I2CM_NACK_RCVD_IRQ?EIO:0;
		}
		usleep(10);
	}
	qp_write(hdmi,QP_I2CM_CONTROL0,1);
	RET(ETIMEDOUT);
}

static int qp_i2c_byte(dw_hdmi_qp*hdmi,uint8_t reg,uint8_t*value,bool read,bool segment){
	uint32_t operation=read?(segment?QP_I2CM_EXT_READ:QP_I2CM_FM_READ):
		QP_I2CM_FM_WRITE;
	hdmi->i2c_status=0;
	qp_write(hdmi,QP_MAINUNIT_1_INT_CLEAR,QP_I2CM_IRQS);
	if(!read)qp_write(hdmi,QP_I2CM_INTERFACE_WRDATA_0_3,*value);
	qp_mod(hdmi,QP_I2CM_INTERFACE_CONTROL0,QP_I2CM_ADDR,(uint32_t)reg<<12);
	qp_mod(hdmi,QP_I2CM_INTERFACE_CONTROL0,QP_I2CM_WR_MASK,operation);
	int r=qp_i2c_wait(hdmi);
	qp_mod(hdmi,QP_I2CM_INTERFACE_CONTROL0,QP_I2CM_WR_MASK,0);
	if(!r&&read)*value=(uint8_t)qp_read(hdmi,QP_I2CM_INTERFACE_RDDATA_0_3);
	return r;
}

static int qp_i2c_xfer(i2c_adapter*adapter,i2c_msg*messages,int count,int*done){
	dw_hdmi_qp*hdmi=adapter?adapter->algo_data:NULL;
	uint8_t target=0,reg=0;
	bool reg_set=false,segment=false;
	int r=0;
	if(done)*done=0;
	if(unlikely(!hdmi||!messages||count<=0||!done))RET(EINVAL);
	qp_mod(hdmi,QP_MAINUNIT_1_INT_MASK_N,QP_I2CM_IRQS,QP_I2CM_IRQS);
	for(int i=0;i<count&&!r;i++){
		i2c_msg*message=&messages[i];
		if(unlikely(!message->len||!message->buf||(message->flags&~I2C_M_RD))){
			r=ENOTSUP;
			break;
		}
		if(message->addr==QP_DDC_SEGMENT_ADDR&&!(message->flags&I2C_M_RD)&&message->len==1){
			segment=true;
			qp_mod(hdmi,QP_I2CM_INTERFACE_CONTROL1,QP_I2CM_SEG_ADDR|QP_I2CM_SEG_PTR,QP_DDC_SEGMENT_ADDR|((uint32_t)message->buf[0]<<7));
			(*done)++;
			continue;
		}
		if(target!=(uint8_t)message->addr){
			target=(uint8_t)message->addr;
			reg_set=false;
			qp_mod(hdmi,QP_I2CM_INTERFACE_CONTROL0,QP_I2CM_SLVADDR,(uint32_t)target<<5);
		}
		if(message->flags&I2C_M_RD){
			if(!reg_set){
				reg=0;
				reg_set=true;
			}
			for(unsigned j=0;j<message->len&&!r;j++)
				r=qp_i2c_byte(hdmi,reg++,&message->buf[j],true,segment);
			segment=false;
		}else{
			unsigned j=0;
			if(!reg_set){
				reg=message->buf[j++];
				reg_set=true;
			}
			for(;j<message->len&&!r;j++)
				r=qp_i2c_byte(hdmi,reg++,&message->buf[j],false,false);
		}
		if(!r)(*done)++;
	}
	qp_mod(hdmi,QP_MAINUNIT_1_INT_MASK_N,QP_I2CM_IRQS,0);
	return r;
}

static uint32_t qp_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C;
}

const i2c_algorithm qp_i2c_algorithm={
	.master_xfer=qp_i2c_xfer,
	.functionality=qp_i2c_functionality,
};

static int qp_ddc_read_block(dw_hdmi_qp*hdmi,unsigned block,uint8_t data[128]){
	uint8_t segment=(uint8_t)(block/2U),offset=(uint8_t)((block&1U)*128U);
	i2c_msg messages[3];
	int count=0,done=0,r;
	if(block>=2U)messages[count++]=(i2c_msg){
		.addr=QP_DDC_SEGMENT_ADDR,
		.len=1,
		.buf=&segment,
	};
	messages[count++]=(i2c_msg){
		.addr=QP_DDC_ADDR,
		.len=1,
		.buf=&offset,
	};
	messages[count++]=(i2c_msg){
		.addr=QP_DDC_ADDR,
		.flags=I2C_M_RD,
		.len=128,
		.buf=data,
	};
	r=i2c_transfer(&hdmi->ddc,messages,count,&done);
	return r?:done==count?0:EIO;
}

int qp_ddc_read_byte(dw_hdmi_qp*hdmi,uint8_t address,uint8_t reg,uint8_t*value){
	i2c_msg messages[2]={
		{
			.addr=address,
			.len=1,
			.buf=&reg,
		},
		{
			.addr=address,
			.flags=I2C_M_RD,
			.len=1,
			.buf=value,
		},
	};
	int done=0,r=i2c_transfer(&hdmi->ddc,messages,2,&done);
	return r?:done==2?0:EIO;
}

int qp_ddc_write_byte(dw_hdmi_qp*hdmi,uint8_t address,uint8_t reg,uint8_t value){
	uint8_t data[2]={reg,value};
	i2c_msg message={
		.addr=address,
		.len=2,
		.buf=data,
	};
	int done=0,r=i2c_transfer(&hdmi->ddc,&message,1,&done);
	return r?:done==1?0:EIO;
}

static bool qp_edid_valid(const uint8_t data[128],bool base){
	static const uint8_t header[8]={0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00};
	unsigned sum=0;
	if(base&&memcmp(data,header,sizeof(header)))return false;
	for(unsigned i=0;i<128;i++)sum+=data[i];
	return !(sum&0xffU);
}

static bool qp_timing_equal(const display_timing*a,const display_timing*b){
	return a->clock_khz==b->clock_khz&&a->hdisplay==b->hdisplay&&
		a->vdisplay==b->vdisplay&&a->htotal==b->htotal&&
		a->vtotal==b->vtotal;
}

static void qp_add_mode(display_timing*modes,size_t capacity,size_t*count,const display_timing*mode,bool preferred){
	if(!mode->clock_khz||!mode->hdisplay||!mode->vdisplay)return;
	for(size_t i=0;i<*count;i++){
		if(!qp_timing_equal(&modes[i],mode))continue;
		if(preferred)modes[i].flags|=DISPLAY_TIMING_PREFERRED;
		return;
	}
	if(*count>=capacity)return;
	modes[*count]=*mode;
	if(preferred)modes[*count].flags|=DISPLAY_TIMING_PREFERRED;
	(*count)++;
}

static bool qp_parse_dtd(const uint8_t*dtd,display_timing*mode){
	uint32_t hactive,hblank,vactive,vblank,hoff,hwidth,voff,vwidth;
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
		mode->flags|=dtd[17]&BIT(1)?DISPLAY_TIMING_PHSYNC:
			DISPLAY_TIMING_NHSYNC;
		mode->flags|=dtd[17]&BIT(2)?DISPLAY_TIMING_PVSYNC:
			DISPLAY_TIMING_NVSYNC;
	}
	if(dtd[17]&BIT(7))mode->flags|=DISPLAY_TIMING_INTERLACE;
	return true;
}

static const qp_cea_mode*qp_find_cea(unsigned vic){
	for(size_t i=0;i<ARRAY_SIZE(qp_cea_modes);i++)
		if(qp_cea_modes[i].vic==vic)return &qp_cea_modes[i];
	return NULL;
}

static void qp_parse_cta(const uint8_t data[128],display_timing*modes,size_t capacity,size_t*count){
	unsigned dtd=data[2];
	if(data[0]!=0x02U)return;
	if(!dtd)dtd=127;
	if(dtd<4||dtd>127)return;
	for(unsigned at=4;at<dtd;){
		unsigned tag=data[at]>>5,len=data[at]&0x1fU;
		if(at+1U+len>dtd)break;
		if(tag==2U)for(unsigned i=0;i<len;i++){
			uint8_t svd=data[at+1U+i];
			const qp_cea_mode*cea=qp_find_cea(svd&0x7fU);
			if(cea)qp_add_mode(modes,capacity,count,&cea->timing,svd&BIT(7));
		}
		at+=1U+len;
	}
	for(unsigned at=dtd;at+18U<=127U;at+=18U){
		display_timing timing;
		if(qp_parse_dtd(&data[at],&timing))
			qp_add_mode(modes,capacity,count,&timing,false);
	}
}

int qp_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	dw_hdmi_qp*hdmi=connector?connector->private:NULL;
	uint8_t data[128];
	size_t count=0;
	if(unlikely(!hdmi||!modes||!capacity))RET(EINVAL);
	if(!hdmi->data.no_hpd&&hdmi->data.read_hpd&&hdmi->data.read_hpd(hdmi->data.private)==DISPLAY_CONNECTOR_STATUS_DISCONNECTED)RET(ENODEV);
	if(qp_ddc_read_block(hdmi,0,data)!=0||!qp_edid_valid(data,true))return 0;
	for(unsigned at=54,index=0;at+18U<=126U;at+=18U,index++){
		display_timing timing;
		if(qp_parse_dtd(&data[at],&timing))
			qp_add_mode(modes,capacity,&count,&timing,index==0);
	}
	unsigned extensions=MIN((unsigned)data[126],8U);
	for(unsigned block=1;block<=extensions;block++){
		if(qp_ddc_read_block(hdmi,block,data)!=0||!qp_edid_valid(data,false))
			continue;
		qp_parse_cta(data,modes,capacity,&count);
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	return (int)count;
}

unsigned qp_mode_vic(const display_timing*mode){
	for(size_t i=0;i<ARRAY_SIZE(qp_cea_modes);i++)
		if(qp_timing_equal(mode,&qp_cea_modes[i].timing))return qp_cea_modes[i].vic;
	return 0;
}
