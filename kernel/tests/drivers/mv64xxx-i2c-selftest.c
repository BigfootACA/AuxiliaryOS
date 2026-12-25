/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The address bytes a transfer puts on the bus, against registers in memory
 */

#define TAG "mv64xxx-i2c-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/connections/i2c/mv64xxx-i2c/mv64xxx-i2c.h"

/* The controller's state after a start condition went out. */
#define ST_START   0x08U
#define ST_RESTART 0x10U
#define CTL_IFLG   BIT(3)

static const mv64xxx_i2c_profile test_profile={
	.address=0x00,.extended_address=0x04,.data=0x08,.control=0x0c,
	.status=0x10,.clock=0x14,.soft_reset=0x18,
};

static int start_byte(uint16_t address,uint16_t flags,bool restarted){
	static uint32_t registers[16];
	mv64xxx_i2c*d=zalloc(sizeof(*d));
	i2c_msg msg={.addr=address,.flags=flags};
	int byte;
	if(!d)return -1;
	memset(registers,0,sizeof(registers));
	spinlock_init(&d->state_lock);
	d->base=(uint8_t*)registers,d->profile=&test_profile;
	d->msgs=&msg,d->num_msgs=1,d->active=true,d->ten_bit_restart=restarted;
	registers[test_profile.control/4]=CTL_IFLG;
	registers[test_profile.status/4]=restarted?ST_RESTART:ST_START;
	registers[test_profile.data/4]=0x5a5a;
	(void)mv64xxx_i2c_irq(0,d);
	byte=(int)registers[test_profile.data/4];
	free(d);
	return byte;
}

static int mv64xxx_i2c_selftest(void){
	static const struct{
		uint16_t address,flags;
		bool restarted;
		uint8_t byte;
		const char*what;
	}cases[]={
		{0x50,0,false,0xa0,"a write addresses the 7-bit target"},
		{0x50,I2C_M_RD,false,0xa1,"a read addresses the 7-bit target"},
		{0x234,I2C_M_TEN,false,0xf4,"a 10-bit write starts with the upper bits"},
		{0x234,I2C_M_TEN|I2C_M_RD,false,0xf4,"a 10-bit read starts as a write"},
		{0x234,I2C_M_TEN|I2C_M_RD,true,0xf5,"and reads after the repeated start"},
	};
	unsigned failed=0;
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		int byte=start_byte(cases[i].address,cases[i].flags,cases[i].restarted);
		if(byte==cases[i].byte)continue;
		log_error("FAIL: %s: sent 0x%02x, not 0x%02x",cases[i].what,byte,cases[i].byte);
		failed++;
	}
	log_info("mv64xxx address byte self test: %u failed",failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mv64xxx_i2c,"mv64xxx-i2c","MV64xxx I2C address bytes",mv64xxx_i2c_selftest,SELFTEST_DEFAULT);
