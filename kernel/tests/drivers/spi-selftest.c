/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory SPI controller self tests
 *
 */

#define TAG "spi-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/spi.h>

#define TEST_CHIP_SELECTS 2
#define TEST_MEMORY_SIZE 256

typedef struct spi_test_state{
	spi_controller controller;
	uint8_t memory[TEST_CHIP_SELECTS][TEST_MEMORY_SIZE];
	uint8_t position[TEST_CHIP_SELECTS];
	bool cs_active[TEST_CHIP_SELECTS];
	bool assert_level[TEST_CHIP_SELECTS];
	bool deassert_level[TEST_CHIP_SELECTS];
	bool fail_next;
	unsigned setups;
	unsigned cleanups;
	unsigned prepares;
	unsigned unprepares;
	unsigned assertions;
	unsigned deassertions;
	unsigned transfers;
	uint32_t last_speed_hz;
	uint8_t last_bits_per_word;
}spi_test_state;

static size_t passed,failed;
static unsigned probes[TEST_CHIP_SELECTS],removes[TEST_CHIP_SELECTS];

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static spi_test_state*state_from_spi(spi_device*spi){
	return spi&&spi->controller?(spi_test_state*)spi->controller->data:NULL;
}

static int test_setup(spi_device*spi){
	spi_test_state*state=state_from_spi(spi);
	if(!state)return EINVAL;
	state->setups++;
	return 0;
}

static void test_cleanup(spi_device*spi){
	spi_test_state*state=state_from_spi(spi);
	if(state)state->cleanups++;
}

static int test_prepare(spi_controller*controller,spi_message*message){
	spi_test_state*state=controller->data;
	(void)message;
	state->prepares++;
	return 0;
}

static int test_unprepare(spi_controller*controller,spi_message*message){
	spi_test_state*state=controller->data;
	(void)message;
	state->unprepares++;
	return 0;
}

static void test_set_cs(spi_device*spi,bool active){
	spi_test_state*state=state_from_spi(spi);
	unsigned cs=spi->chip_select;
	bool level=active==!!(spi->mode&SPI_CS_HIGH);
	state->cs_active[cs]=active;
	if(active){
		state->assertions++;
		state->assert_level[cs]=level;
	}else{
		state->deassertions++;
		state->deassert_level[cs]=level;
	}
}

static int test_transfer_one(
	spi_controller*controller,spi_device*spi,spi_transfer*transfer
){
	spi_test_state*state=controller->data;
	unsigned cs=spi->chip_select;
	const uint8_t*tx=transfer->tx_buf;
	uint8_t*rx=transfer->rx_buf;
	size_t i;
	if(!(spi->mode&SPI_NO_CS)&&!state->cs_active[cs])return EIO;
	state->transfers++;
	state->last_speed_hz=transfer->speed_hz?:spi->max_speed_hz;
	state->last_bits_per_word=transfer->bits_per_word?:spi->bits_per_word;
	if(state->fail_next){
		state->fail_next=false;
		return EIO;
	}
	if(tx&&rx){
		for(i=0;i<transfer->len;i++)rx[i]=tx[i];
	}else if(tx&&transfer->len){
		state->position[cs]=tx[0];
		for(i=1;i<transfer->len;i++)
			state->memory[cs][state->position[cs]++]=tx[i];
	}else if(rx){
		for(i=0;i<transfer->len;i++)
			rx[i]=state->memory[cs][state->position[cs]++];
	}
	return 0;
}

static const spi_controller_ops test_ops={
	.setup=test_setup,
	.cleanup=test_cleanup,
	.prepare_message=test_prepare,
	.set_cs=test_set_cs,
	.transfer_one=test_transfer_one,
	.unprepare_message=test_unprepare,
};

static int test_probe(spi_device*spi,const spi_device_id*id){
	unsigned index=id?(unsigned)id->driver_data:TEST_CHIP_SELECTS;
	if(index>=TEST_CHIP_SELECTS)return EINVAL;
	probes[index]++;
	spi->data=(void*)(uintptr_t)(index+1);
	return 0;
}

static int test_remove(spi_device*spi){
	unsigned index=(unsigned)(uintptr_t)spi->data;
	if(index&&index<=TEST_CHIP_SELECTS)removes[index-1]++;
	spi->data=NULL;
	return 0;
}

static const spi_device_id first_ids[]={
	{.name="spi-test-first",.driver_data=0},
	{},
};

static const spi_device_id second_ids[]={
	{.name="spi-test-second",.driver_data=1},
	{},
};

static spi_driver first_driver={
	.name="spi-test-first-driver",
	.id_table=first_ids,
	.probe=test_probe,
	.remove=test_remove,
};

static spi_driver second_driver={
	.name="spi-test-second-driver",
	.id_table=second_ids,
	.probe=test_probe,
	.remove=test_remove,
};

static int spi_selftest(void){
	spi_test_state state,enumerated={0};
	spi_controller dynamic,fixed;
	fdt bus_tree;
	of_node bus_of;
	uint32_t bus_dt[256];
	spi_board_info first_info={
		.modalias="spi-test-first",
		.max_speed_hz=2000000,
		.chip_select=0,
		.bits_per_word=8,
	};
	spi_board_info second_info={
		.modalias="spi-test-second",
		.max_speed_hz=1000000,
		.chip_select=1,
		.mode=SPI_CS_HIGH,
		.bits_per_word=8,
	};
	spi_device invalid,duplicate;
	spi_device*first=NULL,*second=NULL;
	spi_message message;
	spi_transfer transfers[2],corrupt,extra;
	uint8_t command=0x20;
	uint8_t write_data[]={0x20,0x41,0x42,0x43};
	uint8_t read_data[3]={0};
	uint8_t tx[]={0x11,0x22,0x33,0x44};
	uint8_t rx[sizeof(tx)]={0};
	unsigned assert_before,deassert_before;
	int r;
	passed=failed=0;
	memzero(&state,sizeof(state));
	memzero(probes,sizeof(probes));
	memzero(removes,sizeof(removes));
	strlcpy(state.controller.name,"spi-selftest",sizeof(state.controller.name));
	state.controller.bus_num=-1;
	state.controller.num_chipselect=TEST_CHIP_SELECTS;
	state.controller.min_speed_hz=100000;
	state.controller.max_speed_hz=5000000;
	state.controller.mode_bits=SPI_CPHA|SPI_CPOL|SPI_CS_HIGH|SPI_3WIRE|
		SPI_TX_DUAL|SPI_RX_DUAL;
	state.controller.bits_per_word_mask=SPI_BPW_MASK(8)|SPI_BPW_MASK(16);
	state.controller.ops=&test_ops;
	state.controller.data=&state;
	log_debug("=== SPI self test start ===");
	check(spi_register_controller(&state.controller)==0,"register an SPI controller");
	check(!fdt_create_empty_tree(bus_tree=(fdt)bus_dt,sizeof(bus_dt))&&
		fdt_add_subnode(bus_tree,0,"aliases")>=0,"create a device tree with SPI aliases");
	check(fdt_add_subnode(bus_tree,0,"spi@3")>=0,"add a childless SPI controller node");
	check(fdt_setprop_string(bus_tree,of_path_offset(bus_tree,"/aliases"),
		"spi1","/soc/spi@1")==0&&fdt_setprop_string(bus_tree,
		of_path_offset(bus_tree,"/aliases"),"spi2","/soc/spi@2")==0,
		"add sparse SPI bus aliases");
	memzero(&dynamic,sizeof(dynamic));
	strlcpy(dynamic.name,"spi-dynamic",sizeof(dynamic.name));
	dynamic.bus_num=-1,dynamic.num_chipselect=1,dynamic.ops=&test_ops;
	dynamic.bits_per_word_mask=SPI_BPW_MASK(8);
	dynamic.max_speed_hz=5000000;
	dynamic.data=&enumerated;
	int child=fdt_add_subnode(bus_tree,of_path_offset(bus_tree,"/spi@3"),"sensor@0");
	check(child>=0&&!fdt_setprop_u32(bus_tree,child,"reg",0)&&
	      !fdt_setprop_string(bus_tree,child,"compatible","spi-test-default"),
		"describe a child without a device-specific maximum clock");
	bus_of=(of_node){.fdt=&bus_tree,.node=of_path_offset(bus_tree,"/spi@3")};
	dynamic.of_node=&bus_of;
	check(spi_register_controller(&dynamic)==0&&dynamic.bus_num>=3,
		"allocate a dynamic bus number above the highest SPI alias");
	spi_device*default_speed=spi_find_device(&dynamic,0);
	check(default_speed&&default_speed->max_speed_hz==dynamic.max_speed_hz,
		"a child without spi-max-frequency inherits the controller limit");
	int fixed_bus=dynamic.bus_num+1;
	memzero(&fixed,sizeof(fixed));
	strlcpy(fixed.name,"spi-fixed",sizeof(fixed.name));
	fixed.bus_num=fixed_bus,fixed.num_chipselect=1,fixed.ops=&test_ops;
	fixed.bits_per_word_mask=SPI_BPW_MASK(8);
	check(spi_register_controller(&fixed)==0&&fixed.bus_num==fixed_bus,
		"register a fixed alias after an unaliased controller");
	if(fixed.registered)spi_unregister_controller(&fixed);
	if(dynamic.registered)spi_unregister_controller(&dynamic);
	if(!state.controller.registered)goto done;
	check(spi_register_driver(&first_driver)==0,"register a driver before its device");
	first=spi_new_device(&state.controller,&first_info);
	check(first&&first->driver==&first_driver&&probes[0]==1,"bind a driver registered before its device");
	second=spi_new_device(&state.controller,&second_info);
	check(second&&second->driver==NULL,"leave a device unbound before its driver exists");
	check(spi_register_driver(&second_driver)==0&&second&&second->driver==&second_driver&&probes[1]==1,"bind a driver registered after its device");
	check(state.setups==2,"run setup for each registered device");
	if(!first||!second)goto unregister;
	check(spi_write(first,write_data,sizeof(write_data))==0,"write bytes through the controller");
	check(
		spi_write_then_read(first,&command,1,read_data,sizeof(read_data))==0&&memcmp(read_data,&write_data[1],sizeof(read_data))==0,
		"read back bytes with a write-then-read message"
	);
	command=0x20,memzero(read_data,sizeof(read_data));
	check(
		spi_write(first,&command,1)==0&&spi_read(first,read_data,sizeof(read_data))==0&&
		memcmp(read_data,&write_data[1],sizeof(read_data))==0,
		"read bytes with the synchronous read helper"
	);
	memzero(transfers,sizeof(transfers));
	transfers[0].tx_buf=tx,transfers[0].rx_buf=rx;
	transfers[0].len=sizeof(tx),transfers[0].speed_hz=500000;
	check(spi_sync_transfer(first,transfers,1)==0&&memcmp(tx,rx,sizeof(tx))==0,"perform a full-duplex transfer");
	check(state.last_speed_hz==500000&&state.last_bits_per_word==8,"apply per-transfer speed and word-size defaults");
	check(state.prepares==state.unprepares&&state.prepares>0,"prepare and unprepare every valid message");
	check(!state.assert_level[0]&&state.deassert_level[0],"drive an active-low chip select with correct polarity");
	check(spi_write(second,&command,1)==0&&state.assert_level[1]&&!state.deassert_level[1],"drive an active-high chip select with correct polarity");
	memzero(transfers,sizeof(transfers));
	transfers[0].tx_buf=&command,transfers[0].len=1;
	transfers[0].cs_change=true;
	transfers[1].rx_buf=read_data,transfers[1].len=1;
	spi_message_init(&message);
	check(
		spi_message_add_tail(&transfers[0],&message)==0&&spi_message_add_tail(&transfers[1],&message)==0,
		"build a multi-transfer message"
	);
	assert_before=state.assertions,deassert_before=state.deassertions;
	check(
		spi_sync(first,&message)==0&&message.status==0&&message.actual_length==2&&state.assertions==assert_before+2&&
		state.deassertions==deassert_before+2,
		"toggle chip select between cs_change transfers"
	);
	check(spi_message_add_tail(&transfers[0],&message)==EEXIST,"reject a duplicate transfer in one message");
	memzero(&corrupt,sizeof(corrupt)),memzero(&extra,sizeof(extra));
	spi_message_init(&message);
	message.head=message.tail=&corrupt,message.count=1,corrupt.next=&corrupt;
	check(spi_message_add_tail(&extra,&message)==ELOOP,"bound traversal of a corrupt transfer chain");
	check(spi_sync(first,&message)==ELOOP&&message.status==ELOOP,"report a corrupt message through its status field");
	corrupt.next=NULL;
	memzero(transfers,sizeof(transfers));
	transfers[0].tx_buf=tx,transfers[0].len=3;
	transfers[0].bits_per_word=16;
	check(spi_sync_transfer(first,transfers,1)==EINVAL,"reject a partial 16-bit word");
	transfers[0].len=sizeof(tx),transfers[0].bits_per_word=8;
	transfers[0].speed_hz=first->max_speed_hz+1;
	check(spi_sync_transfer(first,transfers,1)==EINVAL,"reject a transfer above the device speed limit");
	transfers[0].speed_hz=0,transfers[0].tx_nbits=SPI_NBITS_DUAL;
	check(spi_sync_transfer(first,transfers,1)==ENOTSUP,"reject a bus width not enabled for the device");
	first->mode|=SPI_3WIRE;
	check(spi_setup(first)==0,"reconfigure a device for three-wire mode");
	transfers[0].tx_nbits=0,transfers[0].rx_buf=rx;
	check(spi_sync_transfer(first,transfers,1)==EINVAL,"reject full duplex in three-wire mode");
	first->mode&=~SPI_3WIRE;
	check(spi_setup(first)==0,"restore full-duplex device mode");
	state.fail_next=true;
	assert_before=state.deassertions;
	check(
		spi_write(first,&command,1)==EIO&&!state.cs_active[0]&&state.deassertions==assert_before+1&&
		state.prepares==state.unprepares&&!mutex_is_locked(&state.controller.bus_lock),
		"release chip select and bus state after a transfer error"
	);
	memzero(&invalid,sizeof(invalid));
	strlcpy(invalid.name,"spi-invalid",sizeof(invalid.name));
	invalid.controller=&state.controller,invalid.chip_select=TEST_CHIP_SELECTS;
	invalid.max_speed_hz=1000000,invalid.bits_per_word=8;
	check(spi_register_device(&invalid)==EINVAL,"reject a chip select outside the controller range");
	invalid.chip_select=1,invalid.mode=SPI_LSB_FIRST;
	check(spi_register_device(&invalid)==ENOTSUP,"reject an unsupported device mode");
	memzero(&duplicate,sizeof(duplicate));
	strlcpy(duplicate.name,"spi-duplicate",sizeof(duplicate.name));
	duplicate.controller=&state.controller,duplicate.chip_select=0;
	duplicate.max_speed_hz=1000000,duplicate.bits_per_word=8;
	check(spi_register_device(&duplicate)==EEXIST,"reject a duplicate chip select");
	unregister:
	r=first_driver.registered?spi_unregister_driver(&first_driver):0;
	check(r==0&&removes[0]==(first?1U:0U)&&(!first||first->driver==NULL),"unbind devices when a driver is unregistered");
	r=spi_unregister_controller(&state.controller);
	check(r==0&&!state.controller.registered,"unregister a controller and its devices");
	check(
		state.cleanups==(unsigned)((first?1:0)+(second?1:0))&&removes[1]==(second?1U:0U),
		"run remove and cleanup callbacks during teardown"
	);
	if(second_driver.registered)check(spi_unregister_driver(&second_driver)==0,"unregister the remaining SPI driver");
	done:if(first_driver.registered)spi_unregister_driver(&first_driver);
	if(second_driver.registered)spi_unregister_driver(&second_driver);
	if(state.controller.registered)spi_unregister_controller(&state.controller);
	log_info("=== SPI self test done: %zu passed, %zu failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(spi,"spi","SPI self test",spi_selftest,SELFTEST_DEFAULT);
