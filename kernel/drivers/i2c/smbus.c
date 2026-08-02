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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/i2c.h>

static int smbus_transfer(i2c_adapter*adap,i2c_msg*msgs,int num){
	int r,done;
	r=i2c_transfer(adap,msgs,num,&done);
	if(unlikely(r||done!=num))return r?:EIO;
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
	uint8_t out[I2C_SMBUS_BLOCK_MAX+2];
	uint32_t needed;
	uint16_t msg_flags=flags&I2C_M_TEN;
	i2c_msg msgs[2]={
		{.addr=addr,.flags=msg_flags},
		{.addr=addr,.flags=msg_flags|I2C_M_RD},
	};
	int count,r;
	if(unlikely(!adap||read_write>I2C_SMBUS_READ))RET(EINVAL);
	if(unlikely(flags&I2C_CLIENT_PEC))RET(ENOTSUP);
	switch(size){
		case I2C_SMBUS_QUICK:
			needed=I2C_FUNC_SMBUS_QUICK;
			msgs[0].flags|=read_write==I2C_SMBUS_READ?I2C_M_RD:0;
			count=1;
			break;
		case I2C_SMBUS_BYTE:
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_BYTE:I2C_FUNC_SMBUS_WRITE_BYTE;
			if(read_write==I2C_SMBUS_READ){
				if(unlikely(!data))RET(EINVAL);
				msgs[0].flags|=I2C_M_RD;
				msgs[0].len=1,msgs[0].buf=&data->byte;
			}else msgs[0].len=1,msgs[0].buf=&command;
			count=1;
			break;
		case I2C_SMBUS_BYTE_DATA:
			if(unlikely(!data))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_BYTE_DATA:I2C_FUNC_SMBUS_WRITE_BYTE_DATA;
			out[0]=command,out[1]=data->byte;
			msgs[0].len=read_write==I2C_SMBUS_READ?1:2,msgs[0].buf=out;
			msgs[1].len=1,msgs[1].buf=&data->byte;
			count=read_write==I2C_SMBUS_READ?2:1;
			break;
		case I2C_SMBUS_WORD_DATA:
			if(unlikely(!data))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_WORD_DATA:I2C_FUNC_SMBUS_WRITE_WORD_DATA;
			out[0]=command,out[1]=(uint8_t)data->word,out[2]=(uint8_t)(data->word>>8);
			msgs[0].len=read_write==I2C_SMBUS_READ?1:3,msgs[0].buf=out;
			msgs[1].len=2,msgs[1].buf=out;
			count=read_write==I2C_SMBUS_READ?2:1;
			break;
		case I2C_SMBUS_PROC_CALL:
			if(unlikely(!data))RET(EINVAL);
			needed=I2C_FUNC_SMBUS_PROC_CALL;
			out[0]=command,out[1]=(uint8_t)data->word;
			out[2]=(uint8_t)(data->word>>8);
			msgs[0].len=3,msgs[0].buf=out;
			msgs[1].len=2,msgs[1].buf=out;
			count=2;
			break;
		case I2C_SMBUS_I2C_BLOCK_BROKEN:
			if(unlikely(!data))RET(EINVAL);
			size=I2C_SMBUS_I2C_BLOCK_DATA;
			if(read_write==I2C_SMBUS_READ)
				data->block[0]=I2C_SMBUS_BLOCK_MAX;
			/* fall through */
		case I2C_SMBUS_I2C_BLOCK_DATA:
			if(unlikely(!data||!data->block[0]||
			   data->block[0]>I2C_SMBUS_BLOCK_MAX))RET(EINVAL);
			needed=read_write==I2C_SMBUS_READ?
				I2C_FUNC_SMBUS_READ_I2C_BLOCK:
				I2C_FUNC_SMBUS_WRITE_I2C_BLOCK;
			out[0]=command;
			msgs[0].len=1,msgs[0].buf=out;
			if(read_write==I2C_SMBUS_READ){
				msgs[1].len=data->block[0],msgs[1].buf=&data->block[1];
				count=2;
			}else{
				memcpy(out+1,data->block+1,data->block[0]);
				msgs[0].len=(uint16_t)(data->block[0]+1),count=1;
			}
			break;
		case I2C_SMBUS_BLOCK_DATA:
		case I2C_SMBUS_BLOCK_PROC_CALL:RET(ENOTSUP);
		default:RET(EINVAL);
	}
	if(unlikely((i2c_get_functionality(adap)&needed)!=needed))RET(ENOTSUP);
	if(unlikely((r=smbus_transfer(adap,msgs,count))!=0))return r;
	if((size==I2C_SMBUS_WORD_DATA&&read_write==I2C_SMBUS_READ)||
	   size==I2C_SMBUS_PROC_CALL)
		data->word=out[0]|((uint16_t)out[1]<<8);
	return 0;
}

int i2c_smbus_read_byte(i2c_client*client,uint8_t*value){
	union i2c_smbus_data data={0};
	int r;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely((r=smbus_client(client))!=0))return r;
	r=i2c_smbus_xfer(client->adapter,client->addr,client->flags,
		I2C_SMBUS_READ,0,I2C_SMBUS_BYTE,&data);
	if(!r)*value=data.byte;
	return r;
}

int i2c_smbus_write_byte(i2c_client*client,uint8_t value){
	int r;
	if(unlikely((r=smbus_client(client))!=0))return r;
	return i2c_smbus_xfer(client->adapter,client->addr,client->flags,
		I2C_SMBUS_WRITE,value,I2C_SMBUS_BYTE,NULL);
}

int i2c_smbus_read_byte_data(i2c_client*client,uint8_t command,uint8_t*value){
	union i2c_smbus_data data={0};
	int r;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely((r=smbus_client(client))!=0))return r;
	r=i2c_smbus_xfer(client->adapter,client->addr,client->flags,
		I2C_SMBUS_READ,command,I2C_SMBUS_BYTE_DATA,&data);
	if(!r)*value=data.byte;
	return r;
}

int i2c_smbus_write_byte_data(i2c_client*client,uint8_t command,uint8_t value){
	union i2c_smbus_data data={.byte=value};
	int r;
	if(unlikely((r=smbus_client(client))!=0))return r;
	return i2c_smbus_xfer(client->adapter,client->addr,client->flags,
		I2C_SMBUS_WRITE,command,I2C_SMBUS_BYTE_DATA,&data);
}

int i2c_smbus_read_word_data(i2c_client*client,uint8_t command,uint16_t*value){
	union i2c_smbus_data data={0};
	int r;
	if(unlikely(!value))RET(EINVAL);
	if(unlikely((r=smbus_client(client))!=0))return r;
	r=i2c_smbus_xfer(client->adapter,client->addr,client->flags,
		I2C_SMBUS_READ,command,I2C_SMBUS_WORD_DATA,&data);
	if(!r)*value=data.word;
	return r;
}

int i2c_smbus_write_word_data(i2c_client*client,uint8_t command,uint16_t value){
	union i2c_smbus_data data={.word=value};
	int r;
	if(unlikely((r=smbus_client(client))!=0))return r;
	return i2c_smbus_xfer(client->adapter,client->addr,client->flags,
		I2C_SMBUS_WRITE,command,I2C_SMBUS_WORD_DATA,&data);
}
