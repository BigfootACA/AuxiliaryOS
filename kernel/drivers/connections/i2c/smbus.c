/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * I2C SMBus protocol helpers
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>

#define SMBUS_PEC_POLY (0x1070U<<3)

static uint8_t smbus_crc8(uint16_t data){
	int i;
	for(i=0;i<8;i++){
		if(data&0x8000)data^=SMBUS_PEC_POLY;
		data<<=1;
	}
	return (uint8_t)(data>>8);
}

static uint8_t smbus_pec(uint8_t crc,const uint8_t*buf,size_t len){
	size_t i;
	for(i=0;i<len;i++)crc=smbus_crc8((uint16_t)(crc^buf[i])<<8);
	return crc;
}

static uint8_t smbus_msg_pec(uint8_t pec,const i2c_msg*msg){
	uint8_t addr=(uint8_t)((msg->addr<<1)|!!(msg->flags&I2C_M_RD));
	pec=smbus_pec(pec,&addr,1);
	return smbus_pec(pec,msg->buf,msg->len);
}

static void smbus_add_pec(i2c_msg*msg){
	msg->buf[msg->len]=smbus_msg_pec(0,msg);
	msg->len++;
}

static int smbus_check_pec(uint8_t partial,i2c_msg*msg){
	uint8_t received,expected;
	if(unlikely(!msg->len))RET(EPROTO);
	received=msg->buf[--msg->len];
	expected=smbus_msg_pec(partial,msg);
	if(received==expected)return 0;
	return EBADMSG;
}

static int smbus_transfer(i2c_adapter*adap,i2c_msg*msgs,int num){
	int r,done;
	r=i2c_transfer(adap,msgs,num,&done);
	if(unlikely(r||done!=num)){
		if(r)return r;
		return EIO;
	}
	return 0;
}

static int smbus_client(i2c_client*client){
	if(unlikely(!client||!client->registered||!client->adapter))RET(ENODEV);
	return 0;
}

int i2c_smbus_xfer(
	i2c_adapter*adap,uint16_t addr,uint16_t flags,
	uint8_t read_write,uint8_t command,uint32_t size,
	union i2c_smbus_data*data
){
	uint8_t out[I2C_SMBUS_BLOCK_MAX+3]={0};
	uint8_t in[I2C_SMBUS_BLOCK_MAX+2]={0};
	uint32_t needed;
	uint16_t msg_flags=flags&I2C_M_TEN;
	i2c_msg msgs[2]={
		{
			.addr=addr,
			.flags=msg_flags,
			.len=1,
			.buf=out,
		},{
			.addr=addr,
			.flags=msg_flags|I2C_M_RD,
			.buf=in,
		},
	};
	uint8_t partial_pec=0;
	bool wants_pec;
	int count,r;
	if(unlikely(!adap||read_write>I2C_SMBUS_READ))RET(EINVAL);
	out[0]=command;
	switch(size){
		case I2C_SMBUS_QUICK:
			needed=I2C_FUNC_SMBUS_QUICK;
			msgs[0].len=0;
			msgs[0].flags|=read_write==I2C_SMBUS_READ?I2C_M_RD:0;
			count=1;
			break;
		case I2C_SMBUS_BYTE:
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_BYTE:I2C_FUNC_SMBUS_WRITE_BYTE;
			if(read_write==I2C_SMBUS_READ){
				if(unlikely(!data))RET(EINVAL);
				msgs[0].flags|=I2C_M_RD;
			}else out[0]=command;
			count=1;
			break;
		case I2C_SMBUS_BYTE_DATA:
			if(unlikely(!data))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_BYTE_DATA:I2C_FUNC_SMBUS_WRITE_BYTE_DATA;
			out[1]=data->byte;
			msgs[0].len=read_write==I2C_SMBUS_READ?1:2;
			msgs[1].len=1;
			count=read_write==I2C_SMBUS_READ?2:1;
			break;
		case I2C_SMBUS_WORD_DATA:
			if(unlikely(!data))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_WORD_DATA:I2C_FUNC_SMBUS_WRITE_WORD_DATA;
			out[1]=(uint8_t)data->word,out[2]=(uint8_t)(data->word>>8);
			msgs[0].len=read_write==I2C_SMBUS_READ?1:3;
			msgs[1].len=2;
			count=read_write==I2C_SMBUS_READ?2:1;
			break;
		case I2C_SMBUS_PROC_CALL:
			if(unlikely(!data))RET(EINVAL);
			needed=I2C_FUNC_SMBUS_PROC_CALL;
			out[0]=command,out[1]=(uint8_t)data->word;
			out[2]=(uint8_t)(data->word>>8);
			msgs[0].len=3;
			msgs[1].len=2;
			read_write=I2C_SMBUS_READ,count=2;
			break;
		case I2C_SMBUS_I2C_BLOCK_BROKEN:
			if(unlikely(!data))RET(EINVAL);
			size=I2C_SMBUS_I2C_BLOCK_DATA;
			if(read_write==I2C_SMBUS_READ)
				data->block[0]=I2C_SMBUS_BLOCK_MAX;
			/* fall through */
		case I2C_SMBUS_I2C_BLOCK_DATA:
			if(unlikely(!data||!data->block[0]||data->block[0]>I2C_SMBUS_BLOCK_MAX))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_I2C_BLOCK:
				I2C_FUNC_SMBUS_WRITE_I2C_BLOCK;
			out[0]=command;
			msgs[0].len=1;
			if(read_write==I2C_SMBUS_READ){
				msgs[1].len=data->block[0];
				count=2;
			}else{
				memcpy(out+1,data->block+1,data->block[0]);
				msgs[0].len=(uint16_t)(data->block[0]+1),count=1;
			}
			break;
		case I2C_SMBUS_BLOCK_DATA:
			if(unlikely(!data))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_BLOCK_DATA:
				I2C_FUNC_SMBUS_WRITE_BLOCK_DATA;
			if(read_write==I2C_SMBUS_READ){
				msgs[1].flags|=I2C_M_RECV_LEN;
				msgs[1].len=1;
				count=2;
			}else{
				if(unlikely(!data->block[0]||data->block[0]>I2C_SMBUS_BLOCK_MAX))RET(EINVAL);
				out[1]=data->block[0];
				memcpy(out+2,data->block+1,data->block[0]);
				msgs[0].len=(uint16_t)(data->block[0]+2),count=1;
			}
			break;
		case I2C_SMBUS_BLOCK_PROC_CALL:
			if(unlikely(!data||!data->block[0]||data->block[0]>I2C_SMBUS_BLOCK_MAX))RET(EINVAL);
			needed=I2C_FUNC_SMBUS_BLOCK_PROC_CALL;
			out[1]=data->block[0];
			memcpy(out+2,data->block+1,data->block[0]);
			msgs[0].len=(uint16_t)(data->block[0]+2);
			msgs[1].flags|=I2C_M_RECV_LEN;
			msgs[1].len=1;
			read_write=I2C_SMBUS_READ,count=2;
			break;
		default:RET(EINVAL);
	}
	wants_pec=!!(flags&I2C_CLIENT_PEC)&&size!=I2C_SMBUS_QUICK&&
		size!=I2C_SMBUS_I2C_BLOCK_DATA;
	if(wants_pec)needed|=I2C_FUNC_SMBUS_PEC;
	if(unlikely((i2c_get_functionality(adap)&needed)!=needed))RET(ENOTSUP);
	if(wants_pec){
		if(!(msgs[0].flags&I2C_M_RD)){
			if(count==1)smbus_add_pec(&msgs[0]);
			else partial_pec=smbus_msg_pec(0,&msgs[0]);
		}
		if(msgs[count-1].flags&I2C_M_RD)msgs[count-1].len++;
	}
	if(unlikely((r=smbus_transfer(adap,msgs,count))!=0))return r;
	if(wants_pec&&(msgs[count-1].flags&I2C_M_RD)&&unlikely((r=smbus_check_pec(partial_pec,&msgs[count-1]))!=0))return r;
	if(read_write==I2C_SMBUS_READ)switch(size){
		case I2C_SMBUS_BYTE:data->byte=out[0];break;
		case I2C_SMBUS_BYTE_DATA:data->byte=in[0];break;
		case I2C_SMBUS_WORD_DATA:
		case I2C_SMBUS_PROC_CALL:data->word=in[0]|((uint16_t)in[1]<<8);break;
		case I2C_SMBUS_I2C_BLOCK_DATA:
			memcpy(data->block+1,in,data->block[0]);
			break;
		case I2C_SMBUS_BLOCK_DATA:
		case I2C_SMBUS_BLOCK_PROC_CALL:
			if(unlikely(!in[0]||in[0]>I2C_SMBUS_BLOCK_MAX||msgs[1].len<(uint16_t)(in[0]+1)))RET(EPROTO);
			memcpy(data->block,in,(size_t)in[0]+1);
			break;
	}
	return 0;
}

int i2c_smbus_read_byte(i2c_client*client,uint8_t*value){
	union i2c_smbus_data data={0};
	int r;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely((r=smbus_client(client))!=0))return r;
	r=i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,
		I2C_SMBUS_READ,0,I2C_SMBUS_BYTE,&data
	);
	if(!r)*value=data.byte;
	return r;
}

int i2c_smbus_write_byte(i2c_client*client,uint8_t value){
	int r;
	if(unlikely((r=smbus_client(client))!=0))return r;
	return i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,
		I2C_SMBUS_WRITE,value,I2C_SMBUS_BYTE,NULL
	);
}

int i2c_smbus_read_byte_data(i2c_client*client,uint8_t command,uint8_t*value){
	union i2c_smbus_data data={0};
	int r;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely((r=smbus_client(client))!=0))return r;
	r=i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,
		I2C_SMBUS_READ,command,I2C_SMBUS_BYTE_DATA,&data
	);
	if(!r)*value=data.byte;
	return r;
}

int i2c_smbus_write_byte_data(i2c_client*client,uint8_t command,uint8_t value){
	union i2c_smbus_data data={.byte=value};
	int r;
	if(unlikely((r=smbus_client(client))!=0))return r;
	return i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,
		I2C_SMBUS_WRITE,command,I2C_SMBUS_BYTE_DATA,&data
	);
}

int i2c_smbus_read_word_data(i2c_client*client,uint8_t command,uint16_t*value){
	union i2c_smbus_data data={0};
	int r;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely((r=smbus_client(client))!=0))return r;
	r=i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,
		I2C_SMBUS_READ,command,I2C_SMBUS_WORD_DATA,&data
	);
	if(!r)*value=data.word;
	return r;
}

int i2c_smbus_write_word_data(i2c_client*client,uint8_t command,uint16_t value){
	union i2c_smbus_data data={.word=value};
	int r;
	if(unlikely((r=smbus_client(client))!=0))return r;
	return i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,
		I2C_SMBUS_WRITE,command,I2C_SMBUS_WORD_DATA,&data
	);
}
