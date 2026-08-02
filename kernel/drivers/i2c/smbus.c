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
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/i2c.h>

static int smbus_xfer(i2c_client*client,i2c_msg*msgs,int num){
	int r,done;
	if(unlikely(!client||!client->registered||!client->adapter))RET(ENODEV);
	r=i2c_transfer(client->adapter,msgs,num,&done);
	if(unlikely(r||done!=num))return r?:EIO;
	return 0;
}

int i2c_smbus_read_byte(i2c_client*client){
	int r;
	uint8_t value=0;
	i2c_msg msg={.addr=client?client->addr:0,.flags=I2C_M_RD,.len=1,.buf=&value};
	if((r=smbus_xfer(client,&msg,1))!=0)return r;
	return value;
}

int i2c_smbus_write_byte(i2c_client*client,uint8_t value){
	i2c_msg msg={.addr=client?client->addr:0,.len=1,.buf=&value};
	return smbus_xfer(client,&msg,1);
}

int i2c_smbus_read_byte_data(i2c_client*client,uint8_t command){
	int r;
	uint8_t value=0;
	i2c_msg msgs[]={
		{.addr=client?client->addr:0,.len=1,.buf=&command},
		{.addr=client?client->addr:0,.flags=I2C_M_RD,.len=1,.buf=&value},
	};
	if((r=smbus_xfer(client,msgs,ARRAYLEN(msgs)))!=0)return r;
	return value;
}

int i2c_smbus_write_byte_data(i2c_client*client,uint8_t command,uint8_t value){
	uint8_t data[]={command,value};
	i2c_msg msg={.addr=client?client->addr:0,.len=sizeof(data),.buf=data};
	return smbus_xfer(client,&msg,1);
}

int i2c_smbus_read_word_data(i2c_client*client,uint8_t command){
	int r;
	uint8_t value[2]={0};
	i2c_msg msgs[]={
		{.addr=client?client->addr:0,.len=1,.buf=&command},
		{.addr=client?client->addr:0,.flags=I2C_M_RD,.len=2,.buf=value},
	};
	if((r=smbus_xfer(client,msgs,ARRAYLEN(msgs)))!=0)return r;
	return value[0]|((uint16_t)value[1]<<8);
}

int i2c_smbus_write_word_data(i2c_client*client,uint8_t command,uint16_t value){
	uint8_t data[]={command,(uint8_t)value,(uint8_t)(value>>8)};
	i2c_msg msg={.addr=client?client->addr:0,.len=sizeof(data),.buf=data};
	return smbus_xfer(client,&msg,1);
}
