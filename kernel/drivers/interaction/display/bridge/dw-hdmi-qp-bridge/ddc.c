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
#include<kernel/interaction/display/display-edid.h>
#include"dw-hdmi-qp-internal.h"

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

int qp_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	dw_hdmi_qp*hdmi=connector?connector->private:NULL;
	uint8_t data[128];
	size_t count=0;
	int r;
	if(unlikely(!hdmi||!modes||!capacity))RET(EINVAL);
	if(!hdmi->data.no_hpd&&hdmi->data.read_hpd&&hdmi->data.read_hpd(hdmi->data.private)==DISPLAY_CONNECTOR_STATUS_DISCONNECTED)RET(ENODEV);
	if(qp_ddc_read_block(hdmi,0,data)!=0)return 0;
	if(connector&&display_edid_is_television(data))connector->tv_sink=true;
	r=display_edid_append_timings(data,true,modes,capacity,&count);
	if(r&&r!=ENOSPC)return 0;
	unsigned extensions=MIN((unsigned)data[126],8U);
	for(unsigned block=1;block<=extensions;block++){
		if(qp_ddc_read_block(hdmi,block,data)!=0)continue;
		if(connector&&display_edid_is_television(data))connector->tv_sink=true;
		(void)display_edid_append_timings(data,false,modes,capacity,&count);
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	return (int)count;
}
