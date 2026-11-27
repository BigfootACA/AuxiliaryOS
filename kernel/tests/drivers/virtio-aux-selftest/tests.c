/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virtio-aux-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include"virtio-aux-selftest-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/spi.h>
#include<kernel/connections/gpio.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-aux.h>

static bool aux_i2c_submit_hook(virtio_device*vdev,size_t queued){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	if(queued==1||queued==2){
		t->i2c_hold_after_first=true;
		t->i2c_sync_irq=true;
		return true;
	}
	if(queued==0){
		t->i2c_hold_after_first=false;
		return true;
	}
	return false;
}

static void aux_i2c_named_check(bool ok,const char*name){
	log_info("VIRTIO_I2C %s: %s",ok?"PASS":"FAIL",name);
	aux_check(ok,name);
}

typedef struct aux_i2c_remove_race{
	struct aux_test_transport*transport;
	i2c_adapter*adapter;
	completion remove_entered;
	completion remove_release;
	completion transfer_done;
	int remove_result;
	int transfer_result;
	int transfer_count;
}aux_i2c_remove_race;

static aux_i2c_remove_race*aux_i2c_remove_race_state;

static int aux_i2c_remove_race_remove(i2c_client*client){
	(void)client;
	if(!aux_i2c_remove_race_state)return EINVAL;
	complete(&aux_i2c_remove_race_state->remove_entered);
	return wait_for_completion(&aux_i2c_remove_race_state->remove_release);
}

static const i2c_device_id aux_i2c_remove_race_ids[]={
	{.name="virtio-i2c-remove-race"},
	{},
};

static i2c_driver aux_i2c_remove_race_driver={
	.name="virtio-i2c-remove-race",
	.id_table=aux_i2c_remove_race_ids,
	.remove=aux_i2c_remove_race_remove,
};

static int aux_i2c_remove_race_worker(void*data){
	aux_i2c_remove_race*race=data;
	race->remove_result=i2c_shutdown_adapter(race->adapter);
	return 0;
}

static int aux_i2c_remove_race_transfer(void*data){
	aux_i2c_remove_race*race=data;
	uint8_t byte=0;
	i2c_msg msg={.addr=0x50,.len=1,.buf=&byte};
	int done=-1;
	race->transfer_result=i2c_transfer(race->adapter,&msg,1,&done);
	race->transfer_count=done;
	complete(&race->transfer_done);
	return 0;
}

static void aux_test_i2c_remove_race(void){
	aux_i2c_remove_race race={0};
	struct aux_test_transport*t;
	i2c_client*client;
	task*remove_task=NULL,*transfer_task=NULL;
	unsigned requests;
	int r;
	t=zalloc(sizeof(*t));
	aux_check(t!=NULL,"allocate a heap VirtIO I2C removal race transport");
	if(!t)return;
	race.transport=t;
	aux_init(t,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,"virtio-i2c-remove-race");
	t->features|=BIT(0);
	r=virtio_register_device(&t->vdev);
	aux_check(r==0&&t->vdev.driver!=NULL,"bind the VirtIO I2C removal race transport");
	race.adapter=virtio_i2c_get_adapter(&t->vdev);
	r=i2c_register_driver(&aux_i2c_remove_race_driver);
	aux_check(r==0||r==EEXIST,"register the VirtIO I2C removal race driver");
	client=race.adapter?i2c_new_client_device(race.adapter,
		"virtio-i2c-remove-race",0x50):NULL;
	aux_check(client&&client->driver==&aux_i2c_remove_race_driver,
		"bind a client remove callback for the VirtIO I2C race");
	if(!client){
		if(t->vdev.driver)virtio_unregister_device(&t->vdev);
		if(aux_i2c_remove_race_driver.registered)
			(void)i2c_unregister_driver(&aux_i2c_remove_race_driver);
		free(t);
		return;
	}
	completion_init(&race.remove_entered,"virtio-i2c-remove-race-entered");
	completion_init(&race.remove_release,"virtio-i2c-remove-race-release");
	completion_init(&race.transfer_done,"virtio-i2c-remove-race-transfer-done");
	requests=t->requests;
	aux_i2c_remove_race_state=&race;
	remove_task=task_create_kernel_ex("virtio-i2c-remove-race",
		aux_i2c_remove_race_worker,&race,TASK_PRIORITY_DEFAULT,false);
	aux_check(remove_task&&task_start(remove_task)==0,
		"start VirtIO I2C removal while its client callback is held");
	if(!remove_task||selftest_wait_completion(&race.remove_entered)!=0)goto out;
	transfer_task=task_create_kernel_ex("virtio-i2c-racing-transfer",
		aux_i2c_remove_race_transfer,&race,TASK_PRIORITY_DEFAULT,false);
	aux_check(transfer_task&&task_start(transfer_task)==0,
		"start a concurrent VirtIO I2C transfer during removal");
	if(transfer_task)selftest_wait_completion(&race.transfer_done);
	aux_i2c_named_check(transfer_task&&race.transfer_result==ENODEV&&race.transfer_count==0&&
		t->requests==requests,
		"remove admission rejects a concurrent transfer before VirtIO release");
	complete_all(&race.remove_release);
	if(remove_task){
		(void)task_join(remove_task,NULL);
		remove_task=NULL;
	}
	if(transfer_task){
		(void)task_join(transfer_task,NULL);
		transfer_task=NULL;
	}
	aux_i2c_named_check(race.remove_result==0&&t->queue_ready&&
		t->vdev.driver_data!=NULL,
		"I2C adapter removal drains before VirtIO transport release");
	out:
	if(remove_task){
		complete_all(&race.remove_release);
		(void)task_join(remove_task,NULL);
	}
	if(transfer_task)(void)task_join(transfer_task,NULL);
	if(t->vdev.driver){
		r=virtio_unregister_device(&t->vdev);
		aux_i2c_named_check(r==0&&!t->queue_ready&&!t->vdev.driver_data,
			"VirtIO I2C transport is released after the removal barrier");
	}
	aux_i2c_remove_race_state=NULL;
	if(aux_i2c_remove_race_driver.registered)
		(void)i2c_unregister_driver(&aux_i2c_remove_race_driver);
	free(t);
}

static void aux_test_i2c_remove_lifetime(void){
	struct aux_test_transport*t;
	i2c_adapter*adapter;
	i2c_client*owner;
	completion remove_done;
	bool deferred;
	int r;
	t=zalloc(sizeof(*t));
	aux_check(t!=NULL,"allocate a heap VirtIO I2C transport for removal");
	if(!t)return;
	aux_init(t,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,"virtio-i2c-heap-remove");
	t->features|=BIT(0);
	r=virtio_register_device(&t->vdev);
	aux_check(r==0&&t->vdev.driver!=NULL,"bind heap VirtIO I2C transport");
	adapter=virtio_i2c_get_adapter(&t->vdev);
	owner=adapter?i2c_new_client_device(adapter,"virtio-heap-owner",0x62):NULL;
	aux_check(adapter&&owner!=NULL,"create heap VirtIO I2C removal owner");
	if(owner)owner->owned_users=1,owner->dev=(device*)1;
	completion_init(&remove_done,"virtio-i2c-heap-remove-done");
	virtio_i2c_test_set_remove_done(&remove_done);
	r=virtio_unregister_device(&t->vdev);
	deferred=r!=EBUSY;
	aux_check(r==EBUSY,"refuse VirtIO I2C removal while a client owns the adapter");
	if(r==EBUSY){
		if(owner)owner->owned_users=0,owner->dev=NULL;
		r=virtio_unregister_device(&t->vdev);
		aux_check(r==0,"retry VirtIO I2C removal after the owner is released");
	}
	/* Release only after the callback has returned, then watch for stale work. */
	if(owner)owner->owned_users=0,owner->dev=NULL;
	free(t);
	aux_check(!deferred,"remove does not defer after transport release");
	if(deferred)aux_check(
		wait_for_completion_timeout(&remove_done,1000)==ETIMEDOUT,
		"no remove work runs after transport release");
	virtio_i2c_test_set_remove_done(NULL);
}

static void aux_test_i2c_remove_lifetime(void){
	struct aux_test_transport*t,*replacement;
	i2c_adapter*adapter;
	i2c_client*owner;
	completion remove_done;
	void*released;
	int r;
	t=zalloc(sizeof(*t));
	aux_check(t!=NULL,"allocate a heap VirtIO I2C transport for removal");
	if(!t)return;
	aux_init(t,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,"virtio-i2c-heap-remove");
	t->features|=BIT(0);
	r=virtio_register_device(&t->vdev);
	aux_check(r==0&&t->vdev.driver!=NULL,"bind heap VirtIO I2C transport");
	adapter=virtio_i2c_get_adapter(&t->vdev);
	owner=adapter?i2c_new_client_device(adapter,"virtio-heap-owner",0x62):NULL;
	aux_check(adapter&&owner!=NULL,"create heap VirtIO I2C removal owner");
	if(owner)owner->owned_users=1,owner->dev=(device*)1;
	completion_init(&remove_done,"virtio-i2c-heap-remove-done");
	virtio_i2c_test_set_remove_done(&remove_done);
	r=virtio_unregister_device(&t->vdev);
	aux_check(r==EBUSY,"refuse VirtIO I2C removal while a client owns the adapter");
	if(r==EBUSY){
		if(owner)owner->owned_users=0,owner->dev=NULL;
		r=virtio_unregister_device(&t->vdev);
		aux_check(r==0,"retry VirtIO I2C removal after the owner is released");
		virtio_i2c_test_set_remove_done(NULL);
		free(t);
		return;
	}
	/* The pre-fix callback returned success and left a worker behind. */
	if(owner)owner->owned_users=0,owner->dev=NULL;
	released=t;
	free(t);
	replacement=zalloc(sizeof(*replacement));
	aux_check(replacement==released,"reuse the released transport allocation");
	if(replacement){
		replacement->vdev.driver_data=(void*)1;
		wait_for_completion_timeout(&remove_done,1000);
		aux_check(replacement->vdev.driver_data==(void*)1,
			"remove retry does not write after transport release");
		free(replacement);
	}
	virtio_i2c_test_set_remove_done(NULL);
}

static void aux_test_i2c(void){
	struct aux_test_transport without_feature,t;
	i2c_adapter*adapter;
	union i2c_smbus_data smbus={0};
	unsigned requests;
	file*held=NULL,*missing=NULL;
	i2c_client*remove_owner=NULL;
	completion remove_done;
	char path[32]={0};
	uint8_t command[2]={0x10,0x55},read[4]={0};
	const uint8_t block_write[]={0x33,0x03,0x11,0x22,0x33,0xc9};
	i2c_msg msgs[2]={
		{.addr=0x50,.len=sizeof(command),.buf=command},
		{.addr=0x50,.flags=I2C_M_RD,.len=sizeof(read),.buf=read},
	};
	int r,done;
	aux_init(
		&without_feature,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,
		"virtio-i2c-missing-feature"
	);
	r=virtio_register_device(&without_feature.vdev);
	aux_check(
		r==EINVAL&&!without_feature.vdev.driver&&!without_feature.vdev.driver_data&&!without_feature.queue_ready,
		"reject VirtIO I2C without zero-length requests"
	);
	aux_init(&t,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,"virtio-i2c-test");
	t.features|=BIT(0);
	r=virtio_register_device(&t.vdev);
	aux_check(r==0&&t.vdev.driver!=NULL,"bind synthetic VirtIO I2C device");
	adapter=virtio_i2c_get_adapter(&t.vdev);
	aux_check(adapter&&adapter->registered,"publish VirtIO I2C adapter");
	if(adapter){
		aux_check(
			i2c_get_functionality(adapter)==(I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL),
			"advertise Linux VirtIO I2C functionality"
		);
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		aux_check(r==0&&done==(int)ARRAYLEN(msgs),"complete combined I2C write/read");
		aux_check(
			memcmp(read,(uint8_t[]){0xa0,0xa1,0xa2,0xa3},sizeof(read))==0,
			"receive I2C read payload"
		);
		aux_check(t.requests==2&&!t.backend_error,"submit both I2C requests");
		aux_check(t.i2c_addr[0]==0xa0&&t.i2c_addr[1]==0xa0,"encode shifted I2C address");
		aux_check((t.i2c_flags[0]&TEST_I2C_FAIL_NEXT)&&(t.i2c_flags[1]&TEST_I2C_M_RD),"encode I2C grouping and read flags");
		t.i2c_fail_at=(int)t.requests+1;
		done=-1;
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		aux_check(r==0&&done==1,"report consecutive VirtIO I2C completions before an error");
		t.i2c_fail_at=-1;
		smbus.block[0]=3,smbus.block[1]=0x11,smbus.block[2]=0x22;
		smbus.block[3]=0x33;
		r=i2c_smbus_xfer(adapter,0x50,I2C_CLIENT_PEC,I2C_SMBUS_WRITE,0x33,I2C_SMBUS_BLOCK_DATA,&smbus);
		aux_check(r==0,"emulate SMBus block write with PEC");
		aux_check(
			t.i2c_last_write_len==sizeof(block_write)&&memcmp(t.i2c_last_write,block_write,sizeof(block_write))==0,
			"encode Linux-compatible SMBus block write and PEC"
		);
		memzero(&smbus,sizeof(smbus));
		requests=t.requests;
		r=i2c_smbus_xfer(adapter,0x50,0,I2C_SMBUS_WRITE,0x33,I2C_SMBUS_BLOCK_DATA,&smbus);
		aux_check(r==EINVAL&&t.requests==requests,"reject zero-length SMBus block write before transport");
		t.i2c_reply_pec=true;
		r=i2c_smbus_xfer(adapter,0x50,I2C_CLIENT_PEC,I2C_SMBUS_READ,0x44,I2C_SMBUS_BYTE_DATA,&smbus);
		aux_check(r==0&&smbus.byte==0xa0,"validate SMBus PEC read response");
		t.i2c_bad_pec=true;
		r=i2c_smbus_xfer(adapter,0x50,I2C_CLIENT_PEC,I2C_SMBUS_READ,0x44,I2C_SMBUS_BYTE_DATA,&smbus);
		aux_check(r==EBADMSG,"reject invalid SMBus PEC response");
		t.i2c_reply_pec=t.i2c_bad_pec=false;
		r=i2c_smbus_xfer(adapter,0x50,0,I2C_SMBUS_READ,0x44,I2C_SMBUS_BLOCK_DATA,&smbus);
		aux_check(r==ENOTSUP,"do not advertise unsupported SMBus block read");
		virtio_i2c_test_set_submit_hook(aux_i2c_submit_hook);
		t.i2c_hold_after_first=false;
		t.i2c_sync_irq=false;
		t.i2c_held=0;
		t.requests=0;
		adapter->timeout_ms=10;
		done=-1;
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		virtio_i2c_test_set_submit_hook(NULL);
		t.i2c_sync_irq=false;
		adapter->timeout_ms=1000;
		aux_i2c_named_check(r==0&&done==2,
			"VirtIO I2C completion waits for the final submission handoff");
		snprintf(path,sizeof(path),"/dev/i2c-%d",adapter->nr);
		r=file_open(NULL,&held,path,FILE_READ);
		aux_check(r==0&&held!=NULL,"hold an I2C character-device reference");
		remove_owner=i2c_new_client_device(adapter,"virtio-remove-owner",0x61);
		aux_check(remove_owner!=NULL,"create a VirtIO I2C removal owner");
		if(remove_owner)remove_owner->owned_users=1,remove_owner->dev=(device*)1;
	}
	completion_init(&remove_done,"virtio-i2c-remove-done");
	virtio_i2c_test_set_remove_done(&remove_done);
	r=virtio_unregister_device(&t.vdev);
	aux_check(r==EBUSY,
		"refuse VirtIO I2C removal while an adapter client is owned");
	if(remove_owner)remove_owner->owned_users=0,remove_owner->dev=NULL;
	if(r==EBUSY)r=virtio_unregister_device(&t.vdev);
	if(r!=EBUSY)wait_for_completion_timeout(&remove_done,1000);
	virtio_i2c_test_set_remove_done(NULL);
	aux_check(r==0&&!t.queue_ready&&t.vdev.driver_data==NULL,
		"retry VirtIO I2C removal after shutdown is unblocked");
	if(held){
		done=-1;
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		aux_check(
			r==ENODEV&&done==0&&file_open(NULL,&missing,path,FILE_READ)==ENOENT,
			"reject I2C access after transport removal"
		);
		if(missing)file_unref(missing);
		file_unref(held);
	}
	aux_test_i2c_remove_lifetime();
	aux_test_i2c_remove_race();
}

static void aux_test_spi(void){
	struct aux_test_transport t;
	test_spi_config*config;
	spi_controller*controller;
	spi_device*spi=NULL;
	spi_board_info info={0};
	uint8_t tx[4]={0x9f,0x01,0x02,0x03},rx[4]={0};
	spi_transfer transfer={
		.tx_buf=tx,
		.rx_buf=rx,
		.len=sizeof(tx),
		.speed_hz=1000000,
		.bits_per_word=8,
		.tx_nbits=SPI_NBITS_SINGLE,
		.rx_nbits=SPI_NBITS_SINGLE,
		.cs_change=true,
	};
	int r;
	aux_init(&t,AUX_TEST_SPI,TEST_VIRTIO_ID_SPI,"virtio-spi-test");
	config=(test_spi_config*)t.config;
	config->cs_max_number=2;
	config->cs_change_supported=1;
	config->bits_per_word_mask=virtio_cpu_to_le32(SPI_BPW_MASK(8));
	config->mode_func_supported=virtio_cpu_to_le32(
		TEST_SPI_CPHA_0|
		TEST_SPI_CPHA_1|TEST_SPI_CPOL_0|TEST_SPI_CPOL_1|
		TEST_SPI_CS_HIGH|TEST_SPI_LSB_FIRST|TEST_SPI_LOOP
	);
	config->max_freq_hz=virtio_cpu_to_le32(12000000);
	t.config_size=sizeof(*config);
	r=virtio_register_device(&t.vdev);
	aux_check(r==0&&t.vdev.driver!=NULL,"bind synthetic VirtIO SPI device");
	controller=virtio_spi_get_controller(&t.vdev);
	aux_check(controller&&controller->registered,"publish VirtIO SPI controller");
	if(controller){
		strlcpy(info.modalias,"virtio-spi-loop",sizeof(info.modalias));
		info.max_speed_hz=4000000;
		info.chip_select=1;
		info.mode=SPI_MODE_3|SPI_CS_HIGH;
		info.bits_per_word=8;
		spi=spi_new_device(controller,&info);
		aux_check(spi!=NULL,"register SPI device on synthetic controller");
	}
	if(spi){
		r=spi_sync_transfer(spi,&transfer,1);
		aux_check(r==0&&!t.backend_error,"complete VirtIO SPI transfer");
		aux_check(memcmp(tx,rx,sizeof(tx))==0,"complete SPI full-duplex payload");
		aux_check(
			t.requests==1&&t.spi_header.chip_select_id==1&&t.spi_header.bits_per_word==8&&t.spi_header.cs_change==1,
			"encode SPI transfer attributes"
		);
		aux_check(
			virtio_le32_to_cpu(t.spi_header.freq)==1000000&&
			(virtio_le32_to_cpu(t.spi_header.mode)&(SPI_CPHA|SPI_CPOL|SPI_CS_HIGH))==(SPI_CPHA|SPI_CPOL|SPI_CS_HIGH),
			"encode SPI speed and mode"
		);
		spi_unregister_device(spi);
	}
	virtio_unregister_device(&t.vdev);
	aux_check(!t.queue_ready,"remove VirtIO SPI queue");
}

static void aux_test_gpio(void){
	struct aux_test_transport t;
	test_gpio_config*config;
	gpio_chip*chip;
	gpio_desc*desc=NULL;
	int r;
	aux_init(&t,AUX_TEST_GPIO,TEST_VIRTIO_ID_GPIO,"virtio-gpio-test");
	config=(test_gpio_config*)t.config;
	config->ngpio=virtio_cpu_to_le16(ARRAYLEN(t.gpio_value));
	t.config_size=sizeof(*config);
	r=virtio_register_device(&t.vdev);
	aux_check(r==0&&t.vdev.driver!=NULL,"bind synthetic VirtIO GPIO device");
	chip=gpiochip_find_by_device(&t.dev);
	aux_check(chip&&chip->registered&&chip->ngpio==ARRAYLEN(t.gpio_value),"publish VirtIO GPIO chip");
	if(chip){
		desc=gpio_to_desc(chip,1,GPIO_ACTIVE_HIGH);
		aux_check(desc&&gpiod_request(desc,"virtio-gpio-test")==0,"request VirtIO GPIO line");
	}
	if(desc){
		aux_check(
			gpiod_direction_output(desc,true)==0&&t.gpio_value[1]==1&&t.gpio_direction[1]==TEST_GPIO_DIR_OUT,
			"drive VirtIO GPIO output"
		);
		aux_check(gpiod_get_value(desc)==1,"read VirtIO GPIO value");
		aux_check(gpiod_get_direction(desc)==GPIO_DIRECTION_OUTPUT,"read VirtIO GPIO output direction");
		aux_check(gpiod_direction_input(desc)==0&&t.gpio_direction[1]==TEST_GPIO_DIR_IN,"switch VirtIO GPIO to input");
		gpiod_put(desc);
		aux_check(t.gpio_direction[1]==TEST_GPIO_DIR_NONE,"release VirtIO GPIO line");
	}
	aux_check(t.requests>=6&&!t.backend_error,"complete VirtIO GPIO requests");
	virtio_unregister_device(&t.vdev);
	aux_check(!t.queue_ready,"remove VirtIO GPIO queue");
}

static int virtio_aux_selftest(void){
	aux_passed=aux_failed=0;
	log_info("=== VirtIO auxiliary self test start ===");
	aux_test_i2c();
	aux_test_spi();
	aux_test_gpio();
	log_info(
		"=== VirtIO auxiliary self test done: %zu passed, %zu failed ===",
		aux_passed,aux_failed
	);
	return aux_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virtio_aux,"virtio-aux","VirtIO auxiliary self test",virtio_aux_selftest,SELFTEST_DEFAULT);
