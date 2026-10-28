// SPDX-License-Identifier: GPL-2.0-only
#define TAG "nt36532-startup-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include "../../drivers/interaction/input/touchscreen/novatek-nt36532/novatek-nt36532.h"

typedef struct startup_fixture{
	spi_controller controller;
	spi_device*spi;
	nvt_ts ts;
	fdt tree;
	uint64_t attempt_at,reset_at;
	unsigned attempts,step,fail_step,bad_attempts;
	int error;
	bool sequence,delays;
	uint8_t tx[NVT_XFER_LEN],rx[NVT_XFER_LEN];
	uint64_t storage[128];
}startup_fixture;

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static int transfer_one(spi_controller*controller,spi_device*spi,spi_transfer*transfer){
	startup_fixture*f=controller->data;
	const uint8_t*tx=transfer->tx_buf;
	uint8_t*rx=transfer->rx_buf;
	static const uint8_t lengths[]={3,2,3,7,8};
	static const uint8_t commands[]={0xff,0xbe,0xff,0x84,0x04};
	unsigned step=f->step;
	uint64_t now=timer_read_tick(),freq=timer_read_freq();
	if(!tx)return EINVAL;
	if(transfer->len==3&&tx[0]==0xff&&tx[1]==(NVT_SWRST_SIF_ADDR>>15)&&
		tx[2]==((NVT_SWRST_SIF_ADDR>>7)&0xffU)){
		if(f->attempts&&now-f->attempt_at<freq/100U)f->delays=false;
		f->attempt_at=now;
		f->attempts++;
		step=0;
	}
	if(step>=ARRAY_SIZE(lengths)||transfer->len!=lengths[step]||tx[0]!=commands[step]||
		spi->mode!=SPI_MODE_0||spi->bits_per_word!=8){
		f->sequence=false;
		return EINVAL;
	}
	if(step==1){
		if(tx[1]!=NVT_CMD_BOOTLOADER_RESET)f->sequence=false;
		f->reset_at=now;
	}else if(step==2){
		if(tx[1]!=(NVT_CHIP_VER_TRIM_ADDR>>15)||
			tx[2]!=((NVT_CHIP_VER_TRIM_ADDR>>7)&0xffU))f->sequence=false;
		if(now-f->reset_at<freq/200U)f->delays=false;
	}else if(step==3){
		for(unsigned i=1;i<transfer->len;i++)if(tx[i])f->sequence=false;
	}
	f->step=step+1U;
	if(f->attempts<=f->bad_attempts&&step==f->fail_step&&f->error)return f->error;
	if(step==4){
		if(!rx)return EINVAL;
		memzero(rx,transfer->len);
		if(f->attempts>f->bad_attempts){
			rx[5]=0x32,rx[6]=0x65,rx[7]=0x03;
		}
	}
	return 0;
}

static const spi_controller_ops controller_ops={.transfer_one=transfer_one};

static void reset_fixture(startup_fixture*f,unsigned step,unsigned count,int error){
	f->attempts=f->step=0;
	f->attempt_at=f->reset_at=0;
	f->fail_step=step;
	f->bad_attempts=count;
	f->error=error;
	f->sequence=f->delays=true;
}

static void retry_cases(startup_fixture*f){
	for(unsigned step=0;step<5;step++){
		reset_fixture(f,step,2,EIO);
		int r=nvt_check_chip_id(&f->ts);
		check(!r&&f->attempts==3&&f->sequence&&f->delays,
			"retry a failed SPI stage with the complete vendor reset and delay sequence");
	}
	reset_fixture(f,4,4,ETIMEDOUT);
	check(!nvt_check_chip_id(&f->ts)&&f->attempts==5&&f->sequence&&f->delays,
		"a transient read timeout can recover on the final attempt");
	reset_fixture(f,4,5,EIO);
	check(nvt_check_chip_id(&f->ts)==EIO&&f->attempts==5,
		"persistent SPI errors stop after five attempts and preserve EIO");
	reset_fixture(f,4,5,0);
	check(nvt_check_chip_id(&f->ts)==ENODEV&&f->attempts==5,
		"an unsupported trim signature remains bounded and distinct from SPI failure");
	reset_fixture(f,4,2,0);
	check(!nvt_check_chip_id(&f->ts)&&f->attempts==3&&f->delays,
		"retry an unready trim signature as well as a transport error");
	reset_fixture(f,0,5,EINVAL);
	check(nvt_check_chip_id(&f->ts)==EINVAL&&f->attempts==1,
		"a permanent configuration error is returned without retrying");
}

static int panel_cases(startup_fixture*f){
	nvt_ts*ts=&f->ts;
	of_node panel,other;
	int r;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EINVAL;
	int node=fdt_add_subnode(f->tree,0,"panel");
	if(node<0||fdt_setprop_u32(f->tree,node,"phandle",1))return EINVAL;
	node=fdt_add_subnode(f->tree,0,"other-panel");
	if(node<0||fdt_setprop_u32(f->tree,node,"phandle",2))return EINVAL;
	node=fdt_add_subnode(f->tree,0,"touchscreen");
	if(node<0||fdt_setprop_u32(f->tree,node,"panel",1))return EINVAL;
	ts->dev.of=(of_node){.fdt=&f->tree,.node=node};
	if(of_find_node_by_phandle(&ts->dev.of,1,&panel)||
		of_find_node_by_phandle(&ts->dev.of,2,&other))return EINVAL;
	reset_fixture(f,0,100,EIO);
	r=nvt_follow_panel(ts);
	check(!r&&ts->follower_registered&&!f->attempts&&!ts->running,
		"a linked touchscreen registers without accessing SPI before panel preparation");
	if(r)return r;
	check(!display_panel_follower_notify_prepared(&other)&&!f->attempts,
		"another panel's prepared event cannot start this touchscreen");
	check(!display_panel_follower_notify_prepared(&panel)&&f->attempts==5&&
		ts->follower.prepare_error==EIO&&!ts->running,
		"only the linked panel starts bounded identification and failure leaves input off");
	check(!display_panel_follower_notify_prepared(&panel)&&f->attempts==5,
		"duplicate prepared events cannot run a second identification loop");
	check(!display_panel_follower_notify_unpreparing(&panel)&&
		!display_panel_follower_notify_prepared(&panel)&&f->attempts==10,
		"a later panel power cycle rearms touchscreen startup");
	r=display_panel_follower_unregister(&ts->follower);
	check(!r,"remove the linked touchscreen follower");
	if(r)return r;
	ts->follower_registered=false;
	if(fdt_delprop(f->tree,node,"panel"))return EINVAL;
	reset_fixture(f,0,100,EIO);
	check(nvt_follow_panel(ts)==EIO&&f->attempts==5&&!ts->follower_registered,
		"a standalone touchscreen retains immediate startup without a panel link");
	return 0;
}

static int startup_selftest(void){
	startup_fixture*f=zalloc(sizeof(*f));
	int r,cleanup;
	if(!f)return ENOMEM;
	passed=failed=0;
	f->controller=(spi_controller){
		.name="nvt-startup-fixture",.bus_num=-1,.num_chipselect=1,
		.max_speed_hz=19200000,.bits_per_word_mask=SPI_BPW_MASK(8),
		.ops=&controller_ops,.data=f,
	};
	spi_board_info info={.modalias="nvt-startup-fixture",.max_speed_hz=19200000,
		.bits_per_word=8};
	r=spi_register_controller(&f->controller);
	if(r)goto done;
	f->spi=spi_new_device(&f->controller,&info);
	if(!f->spi){
		r=errno?:ENOMEM;
		goto done;
	}
	f->ts=(nvt_ts){.spi=f->spi,.tx_buf=f->tx,.rx_buf=f->rx,
		.dev={.id="nvt-startup-fixture"}};
	mutex_init(&f->ts.lock,"nvt-startup-fixture");
	retry_cases(f);
	r=panel_cases(f);
done:
	if(f->ts.follower.registered){
		cleanup=display_panel_follower_unregister(&f->ts.follower);
		if(cleanup)return cleanup;
	}
	if(f->controller.registered){
		cleanup=spi_unregister_controller(&f->controller);
		if(cleanup)return cleanup;
	}
	free(f);
	log_info("NT36532 startup self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(nt36532_startup,"nt36532-startup",
	"NT36532 panel gating and chip identification retries",startup_selftest,SELFTEST_DEFAULT);
