/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory I2C adapter and test clients
 */

#include<defines.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/fs/filesystem.h>
#include<kernel/connections/i2c.h>
#include<kernel/ipc/ipcbus.h>
#include<platform.h>
#include "i2c-selftest.h"
#include"../../drivers/connections/i2c/core/i2c-core-private.h"

#ifdef CONFIG_FULL_SELFTEST
extern int pca954x_test_busy_rollback(void);
#endif

#define DUMMY_EEPROM_ADDR  0x50
#define DUMMY_REG_ADDR     0x2a
#define DUMMY_SILENT_ADDR  0x60
#define DUMMY_PARTIAL_ADDR 0x61
#define DUMMY_SIZE         256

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
static bool retry_test;
static unsigned retry_calls,retry_delay_ms,retry_failures;

static bool i2c_named_assert(bool condition,const char*name){
	log_info("I2C_BUSY_ROLLBACK %s: %s",condition?"PASS":"FAIL",name);
	return condition;
}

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
	uint64_t started;
	dummy_chip*chip;
	int i,j;
	(void)adap;
	if(unlikely(!done))return EINVAL;
	if(retry_test){
		retry_calls++;
		if(retry_delay_ms&&timer_is_initialized()){
			started=timer_read_milliseconds();
			while(timer_read_milliseconds()-started<retry_delay_ms)cpu_relax();
		}
		if(retry_failures){
			retry_failures--;
			return EAGAIN;
		}
	}
	for(i=0;i<num;i++){
		if(msgs[i].addr==DUMMY_SILENT_ADDR)continue;
		if(msgs[i].addr==DUMMY_PARTIAL_ADDR){
			if((msgs[i].flags&I2C_M_RD)&&msgs[i].len)msgs[i].buf[0]=0x6b;
			*done=i;
			return 0;
		}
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

static int i2c_dummy_register(void){
	int r;
	if(dummy_adapter.registered)return 0;
	dummy_adapter.algo=&dummy_algo;
	if((r=i2c_add_adapter(&dummy_adapter))!=0)return r;
	d_eeprom=i2c_new_client_device(&dummy_adapter,"dummy-eeprom",DUMMY_EEPROM_ADDR);
	if(unlikely(!d_eeprom))return errno?:EIO;
	d_regs=i2c_new_client_device(&dummy_adapter,"dummy-registers",DUMMY_REG_ADDR);
	if(unlikely(!d_regs))return errno?:EIO;
	return 0;
}

static int expect(bool condition){
	return condition?0:EIO;
}

static unsigned lifetime_releases;

static void lifetime_release(i2c_adapter*adap){
	(void)adap;
	lifetime_releases++;
}

static int test_i2c_dev_lifetime(void){
	i2c_adapter adap={.name="i2c-dev-lifetime",.nr=-1,.algo=&dummy_algo,.release=lifetime_release};
	char path[32];
	file*fo=NULL;
	uint8_t byte=0;
	size_t done=0;
	int r;
	lifetime_releases=0;
	if(unlikely((r=i2c_add_adapter(&adap))!=0))return r;
	if(unlikely(snprintf(path,sizeof(path),"/dev/i2c-%d",adap.nr)<=0)){
		i2c_del_adapter(&adap);
		return EIO;
	}
	if(unlikely(file_open(NULL,&fo,path,FILE_READ)!=0||!fo||fo->type!=FILE_CHAR||major(fo->rdev)!=89||minor(fo->rdev)!=(unsigned)adap.nr)){
		if(fo)file_unref(fo);
		i2c_del_adapter(&adap);
		return EIO;
	}
	if(unlikely(adap.users!=1||i2c_del_adapter(&adap)!=EBUSY)){
		file_unref(fo);
		i2c_del_adapter(&adap);
		return EIO;
	}
	if(unlikely(i2c_shutdown_adapter(&adap)!=0||adap.registered||!adap.release_pending||lifetime_releases||file_read(fo,&byte,1,&done)!=ENODEV||done)){
		if(fo)file_unref(fo);
		return EIO;
	}
	file_unref(fo);
	fo=NULL;
	if(unlikely(adap.users||lifetime_releases||file_open(NULL,&fo,path,FILE_READ)!=ENOENT))return EIO;
	if(unlikely(i2c_finalize_adapter(&adap)!=0||lifetime_releases!=1))return EIO;
	return 0;
}

static int test_i2c_retries(void){
	uint8_t command=0;
	i2c_msg msg={.addr=DUMMY_EEPROM_ADDR,.len=1,.buf=&command};
	int done=-1,r;
	dummy_adapter.retries=2;
	dummy_adapter.timeout_ms=1000;
	retry_test=true;
	retry_calls=0;
	retry_delay_ms=0;
	retry_failures=2;
	r=i2c_transfer(&dummy_adapter,&msg,1,&done);
	if(unlikely(r||done!=1||retry_calls!=3))goto fail;
	if(timer_is_initialized()){
		dummy_adapter.retries=5;
		dummy_adapter.timeout_ms=1;
		retry_calls=0;
		retry_delay_ms=2;
		retry_failures=5;
		done=-1;
		r=i2c_transfer(&dummy_adapter,&msg,1,&done);
		if(unlikely(r!=EAGAIN||done||retry_calls!=1))goto fail;
	}
	retry_test=false;
	retry_delay_ms=0;
	retry_failures=0;
	dummy_adapter.retries=0;
	dummy_adapter.timeout_ms=1000;
	return 0;
fail:
	retry_test=false;
	retry_delay_ms=0;
	retry_failures=0;
	dummy_adapter.retries=0;
	dummy_adapter.timeout_ms=1000;
	return EIO;
}

static int test_i2c_enumerate_rollback(void){
	uint64_t storage[256];
	fdt tree=storage;
	of_node node={0};
	i2c_adapter adapter={.name="i2c-enumerate-rollback",.nr=-1,.algo=&dummy_algo};
	i2c_adapter*found;
	i2c_client*client;
	file*held=NULL;
	char path[32];
	int bus,child,r,failed=0;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EINVAL;
	bus=fdt_add_subnode(tree,0,"i2c");
	if(bus<0)return EINVAL;
	child=fdt_add_subnode(tree,bus,"first@40");
	if(child<0||fdt_setprop_u32(tree,child,"reg",0x40)||
		fdt_setprop_string(tree,child,"compatible","i2c-enumerate-first"))return EINVAL;
	child=fdt_add_subnode(tree,bus,"second@41");
	if(child<0||fdt_setprop_u32(tree,child,"reg",0x41)||
		fdt_setprop_string(tree,child,"compatible","i2c-enumerate-second"))return EINVAL;
	node.fdt=&tree;
	node.node=bus;
	adapter.of_node=&node;
	i2c_enumerate_test_fail_after(1);
	r=i2c_add_adapter(&adapter);
	i2c_enumerate_test_fail_after(-1);
	if(r!=ENOMEM)failed++;
	client=i2c_find_client(&adapter,0x40);
	if(client)failed++;
	found=i2c_get_adapter(adapter.nr);
	if(found){
		failed++;
		i2c_put_adapter(found);
	}
	if(snprintf(path,sizeof(path),"/dev/i2c-%d",adapter.nr)<=0)return EIO;
	r=file_open(NULL,&held,path,FILE_READ);
	if(r!=ENOENT){
		failed++;
		if(held)file_unref(held);
		held=NULL;
	}
	if(adapter.registered&&(r=i2c_del_adapter(&adapter))!=0)failed++;
	return failed?EIO:0;
}

static int test_i2c_rollback_failure(void){
	uint64_t storage[256];
	fdt tree=storage;
	of_node node={0};
	i2c_adapter adapter={.name="i2c-rollback-failure",.nr=-1,.algo=&dummy_algo};
	char path[96];
	uint8_t info[1024];
	size_t info_len=0;
	unsigned owned=0;
	int bus,child,r,failed=0;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EINVAL;
	bus=fdt_add_subnode(tree,0,"i2c");
	child=fdt_add_subnode(tree,bus,"owned@40");
	if(bus<0||child<0||fdt_setprop_u32(tree,child,"reg",0x40)||
		fdt_setprop_string(tree,child,"compatible","i2c-rollback-owned"))return EINVAL;
	child=fdt_add_subnode(tree,bus,"failure@41");
	if(child<0||fdt_setprop_u32(tree,child,"reg",0x41)||
		fdt_setprop_string(tree,child,"compatible","i2c-rollback-failure"))return EINVAL;
	node.fdt=&tree,node.node=bus,adapter.of_node=&node;
	i2c_enumerate_test_hold_owner(true);
	i2c_enumerate_test_fail_after(1);
	r=i2c_add_adapter(&adapter);
	i2c_enumerate_test_fail_after(-1);
	i2c_enumerate_test_hold_owner(false);
	if(!i2c_named_assert(r==ENOMEM,"enumeration reports the injected failure"))failed++;
	if(!i2c_named_assert(adapter.registered,"busy rollback retains the adapter"))failed++;
	for(i2c_client*it=clients;it;it=it->next)
		if(it->adapter==&adapter&&it->owned_users)owned++;
	if(!i2c_named_assert(owned!=0,"busy rollback retains the owned child"))failed++;
	if(snprintf(path,sizeof(path),"/kernel/i2c/%s",adapter.name)<=0)
		failed++,i2c_named_assert(false,"busy rollback exposes the adapter registry");
	else if(!i2c_named_assert(
		ipcbus_kproperty_get(path,"Info",info,sizeof(info),&info_len,NULL)==0,
		"busy rollback exposes the adapter registry"))failed++;
	for(i2c_client*it=clients;it;it=it->next)
		if(it->adapter==&adapter)it->owned_users=0,it->dev=NULL;
	if(adapter.registered&&
		!i2c_named_assert((r=i2c_del_adapter(&adapter))==0,
		"busy rollback retries teardown after owner release"))failed++;
	return failed?EIO:0;
}

static int test_i2c_bus_publish_rollback(void){
	device bootstrap_dev={0};
	i2c_adapter bootstrap={.name="i2c-publish-bootstrap",.nr=-1,.algo=&dummy_algo};
	device parent={0};
	ipcbus_kproperty*collision=NULL;
	ipcbus_writer writer;
	const void*encoded;
	size_t encoded_length;
	i2c_adapter adapter={.name="i2c-publish-failure",.nr=-1,.algo=&dummy_algo};
	i2c_adapter*found;
	int failed=0;
	int r;
	strlcpy(bootstrap_dev.id,"i2c-publish-bootstrap",sizeof(bootstrap_dev.id));
	bootstrap.dev=&bootstrap_dev;
	if((r=i2c_add_adapter(&bootstrap))!=0)return r;
	strlcpy(parent.id,"i2c-publish-failure",sizeof(parent.id));
	adapter.dev=&parent;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_int(&writer,1);
	if((r=ipcbus_writer_finish(&writer,&encoded,&encoded_length))!=0){
		ipcbus_writer_fini(&writer);
		(void)i2c_del_adapter(&bootstrap);
		return r;
	}
	r=ipcbus_kproperty_create("/kernel/i2c/i2c-publish-failure",
	   "Device",0,encoded,encoded_length,NULL,NULL,&collision);
	ipcbus_writer_fini(&writer);
	if(r){(void)i2c_del_adapter(&bootstrap);return r;}
	r=i2c_add_adapter(&adapter);
	if(r!=EEXIST||adapter.registered||adapter.next)failed++;
	found=i2c_get_adapter(adapter.nr);
	if(found){
		failed++;
		i2c_put_adapter(found);
	}
	if(adapter.registered)(void)i2c_del_adapter(&adapter);
	else{
		i2c_adapter**at;
		spinlock_lock(&i2c_lock);
		for(at=&i2c_adapters;*at&&*at!=&adapter;at=&(*at)->next);
		if(*at)*at=adapter.next;
		adapter.next=NULL;
		spinlock_unlock(&i2c_lock);
	}
	ipcbus_kproperty_destroy(collision);
	if(i2c_del_adapter(&bootstrap)!=0)failed++;
	return failed?EIO:0;
}

static int i2c_selftest(void){
	uint8_t byte=0,command=0x20,read[3]={0},write[]={command,0x41,0x42,0x43};
	i2c_msg five[5]={0};
	i2c_msg msgs[]={
		{.addr=DUMMY_EEPROM_ADDR,.len=1,.buf=&command},
		{.addr=DUMMY_EEPROM_ADDR,.flags=I2C_M_RD,.len=sizeof(read),.buf=read},
	};
	uint16_t word=0;
	int r,done,failures=0;
	if((r=i2c_dummy_register())!=0){log_error("i2c dummy register: %s",strerror(r));return r;}
	if((r=i2c_register_driver(&dummy_client_driver))!=0&&r!=EEXIST)return r;
	if((r=expect(d_regs->driver==&dummy_client_driver&&probe_count==1))!=0)return r;
	#ifdef CONFIG_FULL_SELFTEST
	if((r=pca954x_test_busy_rollback())!=0){
		log_error("I2C pca954x busy rollback: named assertions failed");
		failures++;
	}
	#endif
	if((r=test_i2c_rollback_failure())!=0){
		log_error("I2C busy rollback: retained adapter assertions failed");
		failures++;
	}
	if((r=test_i2c_enumerate_rollback())!=0){
		log_error("I2C enumeration rollback: named assertions failed");
		failures++;
	}
	if(failures)return EIO;
	if((r=test_i2c_bus_publish_rollback())!=0)return r;
	if((r=i2c_smbus_write_byte_data(d_regs,0x10,5))!=0)return r;
	if((r=i2c_smbus_read_byte_data(d_regs,0x10,&byte))!=0||byte!=5)return r?:EIO;
	if((r=i2c_smbus_write_word_data(d_regs,0x12,0xa55a))!=0)return r;
	if((r=i2c_smbus_read_word_data(d_regs,0x12,&word))!=0||word!=0xa55a)return r?:EIO;
	msgs[0].len=sizeof(write);
	msgs[0].buf=write;
	if((r=i2c_transfer(&dummy_adapter,msgs,1,&done))!=0||done!=1)return r?:EIO;
	msgs[0].len=1;
	msgs[0].buf=&command;
	if((r=i2c_transfer(&dummy_adapter,msgs,2,&done))!=0||done!=2)return r?:EIO;
	if((r=expect(read[0]==0x41&&read[1]==0x42&&read[2]==0x43))!=0)return r;
	for(size_t i=0;i<ARRAYLEN(five);i++)five[i].addr=DUMMY_EEPROM_ADDR;
	if((r=i2c_transfer(&dummy_adapter,five,ARRAYLEN(five),&done))!=0||done!=(int)ARRAYLEN(five))return r?:EIO;
	msgs[0].flags=I2C_M_TEN;
	done=-1;
	if((r=i2c_transfer(&dummy_adapter,msgs,1,&done))!=ENOTSUP||done!=0)return EIO;
	if((r=test_i2c_retries())!=0)return r;
	if((r=test_i2c_dev_lifetime())!=0)return r;
	r = i2c_device_selftest();
	if (r)
		return r;
	return 0;
}

REGISTER_DRIVER_SELFTEST(i2c,"i2c","I2C self test",i2c_selftest,SELFTEST_DEFAULT);
