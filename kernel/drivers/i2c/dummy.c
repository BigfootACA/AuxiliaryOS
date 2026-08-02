/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory I2C adapter and test clients
 *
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
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/i2c.h>

#define DUMMY_EEPROM_ADDR 0x50
#define DUMMY_REG_ADDR    0x2a
#define DUMMY_SIZE        256

typedef struct dummy_chip{
	uint8_t data[DUMMY_SIZE];
	uint8_t pos;
}dummy_chip;

typedef struct dummy_state{
	dummy_chip eeprom;
	dummy_chip regs;
}dummy_state;

static dummy_state state;
static i2c_adapter dummy_adapter={.name="i2c-dummy",.nr=-1};
static i2c_client*d_eeprom,*d_regs;
static int probe_count;

static int dummy_client_probe(i2c_client*client,const i2c_device_id*id){
	(void)client;
	(void)id;
	probe_count++;
	return 0;
}

static const i2c_device_id dummy_ids[]={
	{.name="dummy-registers"},
	{},
};

static i2c_driver dummy_client_driver={
	.name="i2c-dummy-client",
	.id_table=dummy_ids,
	.probe=dummy_client_probe,
};

static dummy_chip*get_chip(uint16_t addr){
	switch(addr){
		case DUMMY_EEPROM_ADDR:return &state.eeprom;
		case DUMMY_REG_ADDR:return &state.regs;
		default:return NULL;
	}
}

static int dummy_xfer(i2c_adapter*adap,i2c_msg*msgs,int num,int*done){
	int i,j;
	dummy_chip*chip;
	(void)adap;
	if(unlikely(!done))return EINVAL;
	for(i=0;i<num;i++){
		if(unlikely(!(chip=get_chip(msgs[i].addr))))return ENXIO;
		if(msgs[i].flags&I2C_M_RD){
			for(j=0;j<msgs[i].len;j++)msgs[i].buf[j]=chip->data[chip->pos++];
		}else if(msgs[i].len){
			chip->pos=msgs[i].buf[0];
			for(j=1;j<msgs[i].len;j++)chip->data[chip->pos++]=msgs[i].buf[j];
		}
	}
	*done=num;
	return 0;
}

static uint32_t dummy_functionality(i2c_adapter*adap){
	(void)adap;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_QUICK|I2C_FUNC_SMBUS_BYTE|
		I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA|
		I2C_FUNC_SMBUS_PROC_CALL|I2C_FUNC_SMBUS_I2C_BLOCK;
}

static const i2c_algorithm dummy_algo={
	.master_xfer=dummy_xfer,
	.functionality=dummy_functionality,
};

int i2c_dummy_register(void){
	int r;
	if(dummy_adapter.registered)return 0;
	dummy_adapter.algo=&dummy_algo;
	if((r=i2c_add_adapter(&dummy_adapter))!=0)return r;
	if(unlikely(!(d_eeprom=i2c_new_client_device(&dummy_adapter,
		"dummy-eeprom",DUMMY_EEPROM_ADDR))))return errno?:EIO;
	if(unlikely(!(d_regs=i2c_new_client_device(&dummy_adapter,
		"dummy-registers",DUMMY_REG_ADDR))))return errno?:EIO;
	return 0;
}

static int expect(bool condition){
	return condition?0:EIO;
}

int i2c_selftest(void){
	int r,done;
	uint8_t byte=0,command=0x20,read[3]={0},write[]={command,0x41,0x42,0x43};
	uint16_t word=0;
	i2c_msg five[5]={0};
	i2c_msg msgs[]={
		{.addr=DUMMY_EEPROM_ADDR,.len=1,.buf=&command},
		{.addr=DUMMY_EEPROM_ADDR,.flags=I2C_M_RD,.len=sizeof(read),.buf=read},
	};
	if((r=i2c_dummy_register())!=0)return r;
	if((r=i2c_register_driver(&dummy_client_driver))!=0&&r!=EEXIST)return r;
	if((r=expect(d_regs->driver==&dummy_client_driver&&probe_count==1))!=0)return r;
	if((r=i2c_smbus_write_byte_data(d_regs,0x10,5))!=0)return r;
	if((r=i2c_smbus_read_byte_data(d_regs,0x10,&byte))!=0||byte!=5)return r?:EIO;
	if((r=i2c_smbus_write_word_data(d_regs,0x12,0xa55a))!=0)return r;
	if((r=i2c_smbus_read_word_data(d_regs,0x12,&word))!=0||word!=0xa55a)return r?:EIO;
	msgs[0].len=sizeof(write),msgs[0].buf=write;
	if((r=i2c_transfer(&dummy_adapter,msgs,1,&done))!=0||done!=1)return r?:EIO;
	msgs[0].len=1,msgs[0].buf=&command;
	if((r=i2c_transfer(&dummy_adapter,msgs,2,&done))!=0||done!=2)return r?:EIO;
	if((r=expect(read[0]==0x41&&read[1]==0x42&&read[2]==0x43))!=0)return r;
	for(size_t i=0;i<ARRAYLEN(five);i++)five[i].addr=DUMMY_EEPROM_ADDR;
	if((r=i2c_transfer(&dummy_adapter,five,ARRAYLEN(five),&done))!=0||
		done!=(int)ARRAYLEN(five))return r?:EIO;
	msgs[0].flags=I2C_M_TEN;
	done=-1;
	if((r=i2c_transfer(&dummy_adapter,msgs,1,&done))!=ENOTSUP||done!=0)return EIO;
	return 0;
}
