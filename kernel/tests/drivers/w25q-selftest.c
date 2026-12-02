/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * W25Q SPI NOR synthetic backend self test
 */

#define TAG "w25q-test"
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
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/spi.h>
#include<kernel/storage/mtd.h>
#include"../../drivers/storage/mtd/w25q.h"

#define TEST_STORAGE_BASE UINT32_C(0x01000000)
#define TEST_STORAGE_SIZE 8192U
#define TEST_PAGE_SIZE    256U
#define TEST_SECTOR_SIZE  4096U
#define TEST_JEDEC_ID     UINT32_C(0xef4019)
#define TEST_PARTITION    "w25q-test-part"

#define TEST_CMD_WRITE_ENABLE 0x06
#define TEST_CMD_WRITE_DISABLE 0x04
#define TEST_CMD_READ_STATUS  0x05
#define TEST_CMD_READ_ID      0x9f
#define TEST_CMD_READ_SFDP    0x5a
#define TEST_CMD_READ_4B      0x13
#define TEST_CMD_PROGRAM_4B   0x12
#define TEST_CMD_ERASE_4B     0x21

#define TEST_STATUS_BUSY BIT(0)
#define TEST_STATUS_WEL  BIT(1)
#define TEST_BUSY_POLLS  2U

typedef struct w25q_test_backend{
	spi_controller controller;
	uint8_t memory[TEST_STORAGE_SIZE];
	uint32_t jedec_id;
	uint32_t pending_address;
	uint32_t program_addresses[8];
	uint32_t erase_addresses[4];
	size_t program_lengths[8];
	uint8_t pending_command;
	uint8_t status;
	uint8_t last_read_opcode;
	uint8_t last_program_opcode;
	uint8_t last_erase_opcode;
	unsigned busy_left;
	unsigned setups;
	unsigned cleanups;
	unsigned transfers;
	unsigned write_enables;
	unsigned status_reads;
	unsigned busy_reports;
	unsigned busy_cycles;
	unsigned reads;
	unsigned programs;
	unsigned erases;
	bool cs_active;
	bool backend_error;
}w25q_test_backend;

static w25q_test_backend backend;

static int test_protocol_error(w25q_test_backend*state){
	state->backend_error=true;
	return EIO;
}

static uint32_t test_decode_address(const uint8_t*bytes){
	return ((uint32_t)bytes[1]<<24)|((uint32_t)bytes[2]<<16)|
		((uint32_t)bytes[3]<<8)|bytes[4];
}

static bool test_storage_offset(uint32_t address,size_t len,size_t*offset){
	uint64_t relative;
	if(address<TEST_STORAGE_BASE)return false;
	relative=(uint64_t)address-TEST_STORAGE_BASE;
	if(relative>TEST_STORAGE_SIZE||len>TEST_STORAGE_SIZE-relative)return false;
	if(offset)*offset=(size_t)relative;
	return true;
}

static void test_start_busy(w25q_test_backend*state){
	state->status&=~TEST_STATUS_WEL;
	state->status|=TEST_STATUS_BUSY;
	state->busy_left=TEST_BUSY_POLLS;
	state->busy_cycles++;
}

static int test_program(w25q_test_backend*state,const uint8_t*tx,size_t len){
	uint32_t address,page,target;
	size_t payload,offset,i;
	if(len<=5||len>5+TEST_PAGE_SIZE||(state->status&(TEST_STATUS_BUSY|TEST_STATUS_WEL))!=TEST_STATUS_WEL)
		return test_protocol_error(state);
	address=test_decode_address(tx),payload=len-5;
	page=address&~(TEST_PAGE_SIZE-1U);
	for(i=0;i<payload;i++){
		target=page|((address+(uint32_t)i)&(TEST_PAGE_SIZE-1U));
		if(!test_storage_offset(target,1,NULL))return test_protocol_error(state);
	}
	if(state->programs<ARRAYLEN(state->program_addresses)){
		state->program_addresses[state->programs]=address;
		state->program_lengths[state->programs]=payload;
	}
	for(i=0;i<payload;i++){
		target=page|((address+(uint32_t)i)&(TEST_PAGE_SIZE-1U));
		if(!test_storage_offset(target,1,&offset))
			return test_protocol_error(state);
		state->memory[offset]&=tx[5+i];
	}
	state->last_program_opcode=tx[0];
	state->programs++;
	test_start_busy(state);
	return 0;
}

static int test_erase(w25q_test_backend*state,const uint8_t*tx,size_t len){
	uint32_t address;
	size_t offset;
	if(len!=5||(state->status&(TEST_STATUS_BUSY|TEST_STATUS_WEL))!=TEST_STATUS_WEL)return test_protocol_error(state);
	address=test_decode_address(tx);
	if(address%TEST_SECTOR_SIZE||!test_storage_offset(address,TEST_SECTOR_SIZE,&offset))
		return test_protocol_error(state);
	if(state->erases<ARRAYLEN(state->erase_addresses))
		state->erase_addresses[state->erases]=address;
	memset(state->memory+offset,0xff,TEST_SECTOR_SIZE);
	state->last_erase_opcode=tx[0];
	state->erases++;
	test_start_busy(state);
	return 0;
}

static int test_tx(w25q_test_backend*state,const uint8_t*tx,size_t len){
	if(!tx||!len)return test_protocol_error(state);
	switch(tx[0]){
		case TEST_CMD_WRITE_ENABLE:
			if(len!=1||state->status&TEST_STATUS_BUSY)
				return test_protocol_error(state);
			state->status|=TEST_STATUS_WEL;
			state->write_enables++;
			return 0;
		case TEST_CMD_WRITE_DISABLE:
			if(len!=1||state->status&TEST_STATUS_BUSY)
				return test_protocol_error(state);
			state->status&=~TEST_STATUS_WEL;
			return 0;
		case TEST_CMD_READ_SFDP:
			if(len!=5)return test_protocol_error(state);
			state->pending_command=tx[0];
			return 0;
		case TEST_CMD_READ_STATUS:
		case TEST_CMD_READ_ID:
			if(len!=1)return test_protocol_error(state);
			state->pending_command=tx[0];
			return 0;
		case TEST_CMD_READ_4B:
			if(len!=5||state->status&TEST_STATUS_BUSY)
				return test_protocol_error(state);
			state->pending_command=tx[0];
			state->pending_address=test_decode_address(tx);
			state->last_read_opcode=tx[0];
			return 0;
		case TEST_CMD_PROGRAM_4B:
			return test_program(state,tx,len);
		case TEST_CMD_ERASE_4B:
			return test_erase(state,tx,len);
		default:return test_protocol_error(state);
	}
}

static int test_rx(w25q_test_backend*state,uint8_t*rx,size_t len){
	uint8_t command=state->pending_command;
	size_t offset;
	state->pending_command=0;
	switch(command){
		case TEST_CMD_READ_SFDP:
			memset(rx,0xff,len);
			return 0;
		case TEST_CMD_READ_STATUS:
			if(len!=1)return test_protocol_error(state);
			rx[0]=state->status;
			state->status_reads++;
			if(state->status&TEST_STATUS_BUSY){
				state->busy_reports++;
				if(state->busy_left&&!--state->busy_left)
					state->status&=~TEST_STATUS_BUSY;
			}
			return 0;
		case TEST_CMD_READ_ID:
			if(len!=3)return test_protocol_error(state);
			rx[0]=(uint8_t)(state->jedec_id>>16);
			rx[1]=(uint8_t)(state->jedec_id>>8);
			rx[2]=(uint8_t)state->jedec_id;
			return 0;
		case TEST_CMD_READ_4B:
			if(!test_storage_offset(state->pending_address,len,&offset))
				return test_protocol_error(state);
			memcpy(rx,state->memory+offset,len);
			state->reads++;
			return 0;
		default:return test_protocol_error(state);
	}
}

static int test_setup(spi_device*spi){
	w25q_test_backend*state;
	if(!spi||!spi->controller||!(state=spi->controller->data))return EINVAL;
	state->setups++;
	return 0;
}

static void test_cleanup(spi_device*spi){
	w25q_test_backend*state;
	if(spi&&spi->controller&&(state=spi->controller->data))state->cleanups++;
}

static void test_set_cs(spi_device*spi,bool active){
	w25q_test_backend*state=spi&&spi->controller?spi->controller->data:NULL;
	if(!state)return;
	if(!active&&state->pending_command){
		state->backend_error=true;
		state->pending_command=0;
	}
	state->cs_active=active;
}

static int test_transfer_one(
	spi_controller*controller,spi_device*spi,spi_transfer*transfer
){
	w25q_test_backend*state=controller?controller->data:NULL;
	if(!state||!spi||!transfer||!state->cs_active||spi->chip_select)
		return EIO;
	state->transfers++;
	if(transfer->tx_buf&&transfer->rx_buf)return test_protocol_error(state);
	if(transfer->tx_buf)
		return test_tx(state,transfer->tx_buf,transfer->len);
	if(transfer->rx_buf)
		return test_rx(state,transfer->rx_buf,transfer->len);
	return test_protocol_error(state);
}

static const spi_controller_ops test_ops={
	.setup=test_setup,
	.cleanup=test_cleanup,
	.set_cs=test_set_cs,
	.transfer_one=test_transfer_one,
};

static bool test_erased(const uint8_t*memory,size_t len){
	for(size_t i=0;i<len;i++)if(memory[i]!=0xff)return false;
	return true;
}

static void test_init_device(spi_device*spi,const char*name){
	memzero(spi,sizeof(*spi));
	strlcpy(spi->name,name,sizeof(spi->name));
	spi->controller=&backend.controller;
	spi->max_speed_hz=10000000;
	spi->bits_per_word=8;
}

static int w25q_selftest(void){
	spi_device device={0},unknown={0};
	mtd_info*mtd=NULL,*partition=NULL;
	uint8_t input[40],output[40],ones[40];
	char mtd_name[64]={0};
	size_t retlen;
	unsigned passed=0,failed=0,before;
	int mtd_index=-1,r;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	log_debug("=== W25Q self test start ===");
	memzero(&backend,sizeof(backend));
	memset(backend.memory,0xff,sizeof(backend.memory));
	backend.jedec_id=TEST_JEDEC_ID;
	strlcpy(backend.controller.name,"w25q-selftest",sizeof(backend.controller.name));
	backend.controller.bus_num=-1;
	backend.controller.num_chipselect=1;
	backend.controller.min_speed_hz=100000;
	backend.controller.max_speed_hz=50000000;
	backend.controller.bits_per_word_mask=SPI_BPW_MASK(8);
	backend.controller.ops=&test_ops;
	backend.controller.data=&backend;
	check(w25q_register_driver()==0,"keep W25Q driver registration idempotent");
	r=spi_register_controller(&backend.controller);
	check(r==0,"register the synthetic SPI controller");
	if(r)goto done;
	test_init_device(&device,"spi-nor");
	r=spi_register_device(&device);
	check(r==0&&device.driver&&device.data,"bind a W25Q256 SPI device");
	if(r||!device.data)goto cleanup;
	mtd=w25q_get_mtd(&device);
	check(
		mtd&&mtd->type==MTD_NORFLASH&&(mtd->flags&(MTD_WRITEABLE|MTD_BIT_WRITEABLE))==(MTD_WRITEABLE|MTD_BIT_WRITEABLE)&&
		mtd->size==UINT64_C(32)*1024*1024&&mtd->erasesize==TEST_SECTOR_SIZE&&mtd->writesize==1,
		"publish W25Q256 MTD geometry"
	);
	if(!mtd)goto cleanup;
	strlcpy(mtd_name,mtd->name,sizeof(mtd_name)),mtd_index=mtd->index;
	check(mtd_get_by_name(mtd_name)==mtd&&mtd_get_by_index(mtd_index)==mtd,"publish the flash in the MTD registry");
	r=mtd_add_partition(mtd,TEST_PARTITION,0,TEST_SECTOR_SIZE,false,&partition);
	check(r==0&&partition&&mtd_get_by_name(TEST_PARTITION)==partition,"register an MTD partition below the flash");
	before=backend.transfers,retlen=1;
	r=mtd_read(mtd,TEST_STORAGE_BASE,0,&retlen,NULL);
	r|=mtd_write(mtd,TEST_STORAGE_BASE,0,&retlen,NULL);
	check(r==0&&retlen==0&&backend.transfers==before,"accept zero-length I/O without touching SPI");
	for(size_t i=0;i<sizeof(input);i++)input[i]=(uint8_t)(0xa5^(i*7));
	memset(output,0,sizeof(output));
	r=mtd_write(mtd,TEST_STORAGE_BASE+250,sizeof(input),&retlen,input);
	check(r==0&&retlen==sizeof(input),"program data across a page boundary");
	check(
		backend.programs==2&&backend.program_addresses[0]==TEST_STORAGE_BASE+250&&backend.program_lengths[0]==6&&
		backend.program_addresses[1]==TEST_STORAGE_BASE+256&&backend.program_lengths[1]==34&&backend.last_program_opcode==TEST_CMD_PROGRAM_4B,
		"split four-byte page-program commands at 256 bytes"
	);
	check(backend.write_enables==2&&backend.busy_reports==4&&!backend.backend_error,"honor WEL and poll BUSY for every page");
	r=mtd_read(mtd,TEST_STORAGE_BASE+250,sizeof(output),&retlen,output);
	check(
		r==0&&retlen==sizeof(output)&&!memcmp(input,output,sizeof(input))&&backend.last_read_opcode==TEST_CMD_READ_4B,
		"read data back with a four-byte address command"
	);
	before=backend.busy_reports;
	test_start_busy(&backend),memzero(output,sizeof(output));
	r=mtd_read(mtd,TEST_STORAGE_BASE+250,sizeof(output),&retlen,output);
	check(
		r==0&&!memcmp(input,output,sizeof(input))&&backend.busy_reports==before+TEST_BUSY_POLLS&&!backend.backend_error,
		"wait for BUSY to clear before issuing a read command"
	);
	memset(ones,0xff,sizeof(ones));
	r=mtd_write(mtd,TEST_STORAGE_BASE+250,sizeof(ones),&retlen,ones);
	memzero(output,sizeof(output));
	r|=mtd_read(mtd,TEST_STORAGE_BASE+250,sizeof(output),&retlen,output);
	check(r==0&&!memcmp(input,output,sizeof(input)),"preserve cleared NOR bits until erase");
	before=backend.transfers;
	r=mtd_erase(mtd,TEST_STORAGE_BASE+1,TEST_SECTOR_SIZE);
	check(r==EINVAL&&backend.transfers==before,"reject an unaligned erase before issuing SPI commands");
	backend.memory[TEST_SECTOR_SIZE]=0x5a;
	r=mtd_erase(mtd,TEST_STORAGE_BASE,TEST_SECTOR_SIZE);
	check(
		r==0&&backend.erases==1&&backend.erase_addresses[0]==TEST_STORAGE_BASE&&backend.last_erase_opcode==TEST_CMD_ERASE_4B,
		"erase a sector with a four-byte address command"
	);
	check(test_erased(backend.memory,TEST_SECTOR_SIZE)&&backend.memory[TEST_SECTOR_SIZE]==0x5a,"erase only the selected 4 KiB sector");
	check(
		backend.write_enables==backend.programs+backend.erases&&backend.busy_reports==TEST_BUSY_POLLS*backend.busy_cycles&&
		!(backend.status&(TEST_STATUS_BUSY|TEST_STATUS_WEL))&&!backend.backend_error,
		"complete every WEL and BUSY state transition"
	);
	before=backend.transfers,retlen=1;
	r=mtd_read(mtd,mtd->size,1,&retlen,output);
	r|=mtd_write(mtd,mtd->size,1,&retlen,input);
	check(r==EINVAL&&retlen==0&&backend.transfers==before,"reject MTD I/O beyond flash capacity");
	r=spi_unregister_device(&device);
	check(
		r==0&&!device.registered&&!device.driver&&!device.data&&mtd_get_by_name(TEST_PARTITION)==NULL&&mtd_get_by_name(mtd_name)==NULL&&
		mtd_get_by_index(mtd_index)==NULL,
		"unbind W25Q state and unregister its MTD tree"
	);
	backend.jedec_id=UINT32_C(0x123456);
	test_init_device(&unknown,"spi-nor");
	r=spi_register_device(&unknown);
	check(
		r==0&&unknown.registered&&!unknown.driver&&!unknown.data&&w25q_get_mtd(&unknown)==NULL&&mtd_get_by_name(mtd_name)==NULL,
		"leave an unknown JEDEC device unbound without MTD residue"
	);
	if(unknown.registered){
		r=spi_unregister_device(&unknown);
		check(r==0,"remove the rejected SPI device");
	}
	cleanup:
	if(device.registered)spi_unregister_device(&device);
	if(unknown.registered)spi_unregister_device(&unknown);
	r=spi_unregister_controller(&backend.controller);
	check(r==0&&!backend.controller.registered&&backend.cleanups==2,"remove the synthetic SPI controller and devices");
	done:
	log_info("=== W25Q self test done: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(w25q,"w25q","W25Q self test",w25q_selftest,SELFTEST_DEFAULT);
