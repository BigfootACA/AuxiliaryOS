/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AT24 EEPROM synthetic backend self test
 */

#define TAG "at24-test"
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
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/eeprom/at24.h"

#define TEST_AT24_ADDR 0x50
#define TEST_AT24_SIZE 512
#define TEST_AT24_PAGE 16

typedef struct at24_test_backend{
	i2c_adapter adapter;
	uint8_t memory[TEST_AT24_SIZE];
	uint32_t position;
	unsigned busy;
	unsigned writes;
	unsigned polls;
	unsigned busy_rejections;
	bool bank1_seen;
	bool backend_error;
}at24_test_backend;

static at24_test_backend backend;

static int test_xfer(i2c_adapter*adapter,i2c_msg*msgs,int num,int*done){
	at24_test_backend*t=adapter->algo_data;
	uint32_t bank,position;
	size_t payload;
	int i;
	if(unlikely(!t||!msgs||num<=0||!done))return EINVAL;
	for(i=0;i<num;i++){
		if(msgs[i].addr<TEST_AT24_ADDR||msgs[i].addr>TEST_AT24_ADDR+1)
			return ENXIO;
		bank=msgs[i].addr-TEST_AT24_ADDR;
		if(bank)t->bank1_seen=true;
		if(!msgs[i].len){
			t->polls++;
			if(t->busy){
				t->busy--;
				t->busy_rejections++;
				return ENXIO;
			}
			continue;
		}
		if(t->busy){
			t->busy--;
			t->busy_rejections++;
			return ENXIO;
		}
		if(msgs[i].flags&I2C_M_RD){
			if(t->position/256!=bank||msgs[i].len>TEST_AT24_SIZE-t->position){
				t->backend_error=true;
				return EIO;
			}
			memcpy(msgs[i].buf,t->memory+t->position,msgs[i].len);
			t->position+=msgs[i].len;
			continue;
		}
		position=bank*256+msgs[i].buf[0];
		if(msgs[i].len==1){
			t->position=position;
			continue;
		}
		payload=msgs[i].len-1;
		if(
			position>=TEST_AT24_SIZE||payload>TEST_AT24_SIZE-position||
			position/TEST_AT24_PAGE!=(position+payload-1)/TEST_AT24_PAGE||position/256!=(position+payload-1)/256
		){
			t->backend_error=true;
			return EIO;
		}
		memcpy(t->memory+position,msgs[i].buf+1,payload);
		t->position=position+(uint32_t)payload;
		t->writes++,t->busy=2;
	}
	*done=num;
	return 0;
}

static uint32_t test_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C;
}

static const i2c_algorithm test_algo={
	.master_xfer=test_xfer,
	.functionality=test_functionality,
};

static int at24_selftest(void){
	i2c_client client={.name="at24c04",.addr=TEST_AT24_ADDR};
	uint8_t input[40],output[40];
	unsigned passed=0,failed=0;
	int r;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	log_debug("=== AT24 self test start ===");
	memzero(&backend,sizeof(backend));
	memset(backend.memory,0xff,sizeof(backend.memory));
	strlcpy(backend.adapter.name,"at24-test",sizeof(backend.adapter.name));
	backend.adapter.nr=-1,backend.adapter.algo=&test_algo;
	backend.adapter.algo_data=&backend;
	r=i2c_add_adapter(&backend.adapter);
	check(r==0,"register the synthetic I2C adapter");
	if(r)goto done;
	client.adapter=&backend.adapter;
	r=i2c_register_client(&client);
	check(r==0&&client.driver&&client.data,"bind an AT24C04 client");
	if(r||!client.data)goto cleanup_adapter;
	check(at24_size(&client)==TEST_AT24_SIZE&&at24_page_size(&client)==TEST_AT24_PAGE&&!at24_is_readonly(&client),"publish EEPROM geometry and write access");
	check(at24_read(&client,0,NULL,0)==0&&at24_write(&client,0,NULL,0)==0,"accept zero-length operations");
	for(size_t i=0;i<sizeof(input);i++)input[i]=(uint8_t)(0x30+i);
	memzero(output,sizeof(output));
	r=at24_write(&client,248,input,sizeof(input));
	check(r==0,"write across page and address-bank boundaries");
	check(backend.writes==3&&!backend.backend_error,"split writes at every EEPROM page and bank boundary");
	check(backend.polls==9&&backend.busy_rejections==6,"poll for write-cycle completion after every page");
	r=at24_read(&client,248,output,sizeof(output));
	check(r==0,"read across an address-bank boundary");
	check(!memcmp(input,output,sizeof(input)),"preserve EEPROM contents");
	check(backend.bank1_seen,"select the second I2C address bank");
	check(at24_write(&client,TEST_AT24_SIZE-1,input,2)==EINVAL,"reject a write beyond EEPROM capacity");
	check(at24_read(&client,TEST_AT24_SIZE,output,1)==EINVAL,"reject a read beyond EEPROM capacity");
	r=i2c_unregister_client(&client);
	check(r==0&&!client.data&&!client.driver,"release AT24 state during client removal");
cleanup_adapter:
	r=i2c_del_adapter(&backend.adapter);
	check(r==0,"remove the synthetic I2C adapter");
done:
	log_info("=== AT24 self test done: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(at24,"at24","AT24 self test",at24_selftest,SELFTEST_DEFAULT);
