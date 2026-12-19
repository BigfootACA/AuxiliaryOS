/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-i2c.h"

static uint16_t qup_i2c_addr(i2c_msg*msg){
	return (uint16_t)((msg->addr<<1)|((msg->flags&I2C_M_RD)?1U:0U));
}

unsigned qup_i2c_block_limit(i2c_msg*msg){
	if(!msg)return 0;
	return (msg->flags&I2C_M_RD)?QUP_I2C_RECV_MAX_DATA_LEN:QUP_I2C_READ_LIMIT;
}

static unsigned qup_i2c_block_data_len(
	i2c_msg*msg,unsigned block_pos,unsigned limit
){
	unsigned remaining=msg->len-block_pos*limit;
	return MIN(remaining,limit);
}

static int qup_i2c_build_tags_limit(
	i2c_msg*msg,unsigned block_pos,unsigned block_count,bool last,
	bool smbus_second,uint8_t*tags,unsigned capacity,unsigned*data_len,
	unsigned limit
){
	uint16_t addr;
	unsigned len=0,length;
	if(!msg||!tags||!data_len||!msg->len)return EINVAL;
	if(!limit||block_pos>=block_count)return EINVAL;
	length=qup_i2c_block_data_len(msg,block_pos,limit);
	if(!length)return EINVAL;
	addr=qup_i2c_addr(msg);
	if(smbus_second){
		if(capacity<2)return EOVERFLOW;
		tags[len++]=QUP_I2C_TAG_V2_DATARD_STOP;
		tags[len++]=(uint8_t)length;
		*data_len=length;
		return (int)len;
	}
	if(capacity<QUP_I2C_MAX_TAGS)return EOVERFLOW;
	if(!block_pos){
		tags[len++]=QUP_I2C_TAG_V2_START;
		tags[len++]=(uint8_t)addr;
		if(msg->flags&I2C_M_TEN)tags[len++]=(uint8_t)(addr>>8);
	}
	if(last){
		tags[len++]=(msg->flags&I2C_M_RD)?
			QUP_I2C_TAG_V2_DATARD_STOP:QUP_I2C_TAG_V2_DATAWR_STOP;
	}else if(msg->flags&I2C_M_RD){
		tags[len++]=(block_pos==block_count-1)?
			QUP_I2C_TAG_V2_DATARD_NACK:QUP_I2C_TAG_V2_DATARD;
	}else tags[len++]=QUP_I2C_TAG_V2_DATAWR;
	/* A zero length byte encodes the 256-byte write block. */
	tags[len++]=(uint8_t)((length==QUP_I2C_READ_LIMIT)?0U:length);
	*data_len=length;
	return (int)len;
}

int qup_i2c_build_tags(
	i2c_msg*msg,unsigned block_pos,unsigned block_count,bool last,
	bool smbus_second,uint8_t*tags,unsigned capacity,unsigned*data_len
){
	return qup_i2c_build_tags_limit(
		msg,block_pos,block_count,last,smbus_second,tags,capacity,
		data_len,msg?qup_i2c_block_limit(msg):0
	);
}

int qup_i2c_build_tags_bam(
	i2c_msg*msg,unsigned block_pos,unsigned block_count,bool last,
	uint8_t*tags,unsigned capacity,unsigned*data_len
){
	return qup_i2c_build_tags_limit(
		msg,block_pos,block_count,last,false,tags,capacity,data_len,
		QUP_I2C_BAM_READ_LIMIT
	);
}

int qup_i2c_build_smbus_tags(i2c_msg*msg,uint8_t*tags,unsigned capacity){
	uint16_t addr;
	unsigned len=0;
	if(!msg||!tags||capacity<QUP_I2C_MAX_TAGS)return EINVAL;
	addr=qup_i2c_addr(msg);
	tags[len++]=QUP_I2C_TAG_V2_START;
	tags[len++]=(uint8_t)addr;
	if(msg->flags&I2C_M_TEN)tags[len++]=(uint8_t)(addr>>8);
	tags[len++]=QUP_I2C_TAG_V2_DATARD;
	tags[len++]=1;
	return (int)len;
}
