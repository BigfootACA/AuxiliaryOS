/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "spinand-plane-selftest"
#include"../../drivers/storage/mtd/spinand/spinand-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define TEST_PAGE 2048U
#define TEST_BLOCKS 4U

/* two planes, each with its own cache; bit 12 of a cache address says which */
typedef struct plane_fixture{
	spi_controller controller;
	spi_device spi;
	spinand_data data;
	uint8_t cache[2][TEST_PAGE];
	uint8_t array[TEST_BLOCKS][TEST_PAGE];
	uint8_t page[TEST_PAGE];
	bool writable;
}plane_fixture;

static unsigned passed,failed;

static void check(bool success,const char*model,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s: %s",model,description);
	}
}

static int plane_exec(spi_controller*controller,spi_device*spi,const spi_mem_op*op){
	plane_fixture*fixture=controller->data;
	unsigned plane=op->addr.val>>12&1U,column=op->addr.val&0xfffU,block;
	(void)spi;
	block=(unsigned)(op->addr.val/fixture->data.chip->pages_per_block)%TEST_BLOCKS;
	switch(op->cmd.opcode){
		case SPINAND_CMD_WRITE_ENABLE:fixture->writable=true;return 0;
		case SPINAND_CMD_WRITE_DISABLE:fixture->writable=false;return 0;
		case SPINAND_CMD_SET_FEATURE:return 0;
		case SPINAND_CMD_GET_FEATURE:
			*(uint8_t*)op->data.buf.in=fixture->writable?SPINAND_STATUS_WEL:0;
			return 0;
		case SPINAND_CMD_PROGRAM_LOAD:
			memset(fixture->cache[plane],0xff,TEST_PAGE);
			if(column+op->data.nbytes>TEST_PAGE)return EINVAL;
			memcpy(fixture->cache[plane]+column,op->data.buf.out,op->data.nbytes);
			return 0;
		case SPINAND_CMD_PROGRAM_EXEC:
			memcpy(fixture->array[block],fixture->cache[block&1U],TEST_PAGE);
			return 0;
		case SPINAND_CMD_PAGE_READ:
			memcpy(fixture->cache[block&1U],fixture->array[block],TEST_PAGE);
			return 0;
		case SPINAND_CMD_READ_CACHE:
			if(column+op->data.nbytes>TEST_PAGE)return EINVAL;
			memcpy(op->data.buf.in,fixture->cache[plane]+column,op->data.nbytes);
			return 0;
		default:return EINVAL;
	}
}

static const spi_controller_ops plane_ops={.exec_mem_op=plane_exec};

static void plane_chip(plane_fixture*fixture,const char*model,uint8_t manufacturer,uint8_t id){
	uint8_t bytes[6]={manufacturer,id};
	const spinand_chip*chip=spinand_match_id(bytes,SPINAND_ID_OPCODE_DUMMY);
	bool written=true,read=true;
	if(!chip||strcmp(chip->model,model)||chip->planes_per_lun!=2||chip->page_size!=TEST_PAGE){
		check(false,model,"find a chip with two planes");
		return;
	}
	fixture->data.chip=chip;
	memset(fixture->cache,0,sizeof(fixture->cache));
	memset(fixture->array,0xff,sizeof(fixture->array));
	for(unsigned block=0;block<TEST_BLOCKS;block++){
		memset(fixture->page,(int)(0x11U*(block+1U)),TEST_PAGE);
		if(spinand_program_page(&fixture->data,(uint64_t)block*chip->pages_per_block,fixture->page,
			TEST_PAGE,false,NULL)||memcmp(fixture->array[block],fixture->page,TEST_PAGE))written=false;
	}
	check(written,model,"write every block through the cache of its plane");
	for(unsigned block=0;block<TEST_BLOCKS;block++)
		memset(fixture->array[block],(int)(0x11U*(block+1U)),TEST_PAGE);
	for(unsigned block=0;block<TEST_BLOCKS;block++){
		if(spinand_read_page_cache(&fixture->data,(uint64_t)block*chip->pages_per_block,100,fixture->page,
			16,false,NULL)||fixture->page[0]!=0x11U*(block+1U))read=false;
	}
	check(read,model,"read every block from the cache of its plane");
}

static int spinand_plane_selftest(void){
	static const struct{
		const char*model;
		uint8_t manufacturer,id;
	}chips[]={
		{"MX35LF2GE4AB",0xc2,0x22},
		{"MT29F2G01ABAGD",0x2c,0x24},
		{"MT29F2G01ABBGD",0x2c,0x25},
		{"MT29F4G01ADAGD",0x2c,0x36},
		{"MT29F2G01AAAED",0x2c,0x9f},
		{"S35ML02G300",0x01,0x25},
		{"S35ML04G300",0x01,0x35},
	};
	plane_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return ENOMEM;
	passed=failed=0;
	fixture->controller=(spi_controller){
		.num_chipselect=1,.max_speed_hz=1000000,.ops=&plane_ops,.data=fixture,.registered=true,
	};
	mutex_init(&fixture->controller.bus_lock,"spinand-plane-test");
	fixture->spi=(spi_device){.controller=&fixture->controller,.max_speed_hz=1000000,.registered=true};
	fixture->data.spi=&fixture->spi;
	for(size_t i=0;i<ARRAY_SIZE(chips);i++)
		plane_chip(fixture,chips[i].model,chips[i].manufacturer,chips[i].id);
	free(fixture);
	log_info("SPI NAND plane self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	spinand_plane,"spinand-plane",
	"SPI NAND cache addresses on chips with two planes",spinand_plane_selftest,SELFTEST_DEFAULT
);
