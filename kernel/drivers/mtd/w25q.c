/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Winbond W25Q SPI NOR flash driver
 */

#define TAG "w25q"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/log.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/spi.h>
#include<kernel/mtd.h>
#include<kernel/timer.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/w25q.h>
#include<platform.h>

#define W25Q_CMD_WRITE_ENABLE  0x06
#define W25Q_CMD_READ_STATUS   0x05
#define W25Q_CMD_READ_ID       0x9f
#define W25Q_CMD_READ          0x03
#define W25Q_CMD_PAGE_PROGRAM  0x02
#define W25Q_CMD_SECTOR_ERASE  0x20
#define W25Q_CMD_READ_4B       0x13
#define W25Q_CMD_PROGRAM_4B    0x12
#define W25Q_CMD_ERASE_4B      0x21

#define W25Q_STATUS_BUSY BIT(0)
#define W25Q_STATUS_WEL  BIT(1)
#define W25Q_PAGE_SIZE   256U
#define W25Q_SECTOR_SIZE 4096U
#define W25Q_PROGRAM_TIMEOUT_MS 1000U
#define W25Q_ERASE_TIMEOUT_MS   120000U
#define W25Q_POLL_SPINS 1000000U

typedef struct w25q_chip{
	uint32_t jedec_id;
	uint64_t size;
	const char*model;
}w25q_chip;

typedef struct w25q_data{
	spi_device*spi;
	const w25q_chip*chip;
	mtd_info mtd;
	mutex lock;
	char name[64];
	uint8_t address_width;
	bool removed;
}w25q_data;

static const w25q_chip w25q_chips[]={
	{0xef4013,UINT64_C(512)*1024,"W25Q40"},
	{0xef4014,UINT64_C(1)*1024*1024,"W25Q80"},
	{0xef4015,UINT64_C(2)*1024*1024,"W25Q16"},
	{0xef4016,UINT64_C(4)*1024*1024,"W25Q32"},
	{0xef4017,UINT64_C(8)*1024*1024,"W25Q64"},
	{0xef4018,UINT64_C(16)*1024*1024,"W25Q128"},
	{0xef4019,UINT64_C(32)*1024*1024,"W25Q256"},
	{0xef4020,UINT64_C(64)*1024*1024,"W25Q512"},
};

static spi_driver w25q_driver;

static w25q_data*w25q_get(spi_device*spi){
	w25q_data*data;
	if(unlikely(!spi||spi->driver!=&w25q_driver||!(data=spi->data)||data->removed))
		return NULL;
	return data;
}

static const w25q_chip*w25q_find_chip(uint32_t id){
	for(size_t i=0;i<ARRAYLEN(w25q_chips);i++)
		if(w25q_chips[i].jedec_id==id)return &w25q_chips[i];
	return NULL;
}

static int w25q_read_status(w25q_data*data,uint8_t*status){
	uint8_t command=W25Q_CMD_READ_STATUS;
	if(unlikely(!data||!data->spi||!status))RET(EINVAL);
	return spi_write_then_read(data->spi,&command,1,status,1);
}

static int w25q_wait_ready(w25q_data*data,uint32_t timeout_ms){
	uint64_t deadline=0;
	unsigned spins=W25Q_POLL_SPINS;
	uint8_t status;
	int r;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+timeout_ms;
	for(;;){
		if(unlikely((r=w25q_read_status(data,&status))!=0))return r;
		if(!(status&W25Q_STATUS_BUSY))return 0;
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
}

static int w25q_write_enable(w25q_data*data){
	uint8_t command=W25Q_CMD_WRITE_ENABLE,status;
	CHKRET(spi_write(data->spi,&command,1));
	CHKRET(w25q_read_status(data,&status));
	return status&W25Q_STATUS_WEL?0:EIO;
}

static size_t w25q_command(w25q_data*data,uint8_t command3,uint8_t command4,
	uint64_t address,uint8_t*out){
	unsigned i;
	out[0]=data->address_width==4?command4:command3;
	for(i=0;i<data->address_width;i++)
		out[1+i]=(uint8_t)(address>>(8*(data->address_width-1-i)));
	return 1+data->address_width;
}

static int w25q_mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,
	void*buf){
	w25q_data*data=mtd->priv;
	uint8_t command[5];
	size_t command_len;
	int r;
	*retlen=0;
	if(!len)return 0;
	if(unlikely(!data||data->removed||!data->spi))RET(ENODEV);
	CHKRET(mutex_lock(&data->lock));
	r=w25q_wait_ready(data,W25Q_PROGRAM_TIMEOUT_MS);
	if(!r){
		command_len=w25q_command(data,W25Q_CMD_READ,W25Q_CMD_READ_4B,
			from,command);
		r=spi_write_then_read(data->spi,command,command_len,buf,len);
	}
	if(!r)*retlen=len;
	mutex_unlock(&data->lock);
	return r;
}

static int w25q_mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,
	const void*buf){
	w25q_data*data=mtd->priv;
	const uint8_t*input=buf;
	uint8_t packet[W25Q_PAGE_SIZE+5];
	size_t command_len,chunk;
	int r=0;
	*retlen=0;
	if(!len)return 0;
	if(unlikely(!data||data->removed||!data->spi))RET(ENODEV);
	CHKRET(mutex_lock(&data->lock));
	while(len){
		chunk=MIN(len,(size_t)(W25Q_PAGE_SIZE-to%W25Q_PAGE_SIZE));
		if(unlikely((r=w25q_wait_ready(data,W25Q_PROGRAM_TIMEOUT_MS))!=0||
			(r=w25q_write_enable(data))!=0))break;
		command_len=w25q_command(data,W25Q_CMD_PAGE_PROGRAM,
			W25Q_CMD_PROGRAM_4B,to,packet);
		memcpy(packet+command_len,input,chunk);
		if(unlikely((r=spi_write(data->spi,packet,command_len+chunk))!=0||
			(r=w25q_wait_ready(data,W25Q_PROGRAM_TIMEOUT_MS))!=0))break;
		to+=chunk,input+=chunk,len-=chunk,*retlen+=chunk;
	}
	mutex_unlock(&data->lock);
	return r;
}

static int w25q_mtd_erase(mtd_info*mtd,mtd_erase_info*erase){
	w25q_data*data;
	uint8_t command[5];
	uint64_t address,end;
	size_t command_len;
	int r=0;
	if(unlikely(!mtd||!erase||erase->addr>UINT64_MAX-erase->len))RET(EINVAL);
	data=mtd->priv,end=erase->addr+erase->len;
	if(unlikely(!data||data->removed||!data->spi))RET(ENODEV);
	CHKRET(mutex_lock(&data->lock));
	for(address=erase->addr;address<end;address+=W25Q_SECTOR_SIZE){
		if(unlikely((r=w25q_wait_ready(data,W25Q_ERASE_TIMEOUT_MS))!=0||
			(r=w25q_write_enable(data))!=0))break;
		command_len=w25q_command(data,W25Q_CMD_SECTOR_ERASE,
			W25Q_CMD_ERASE_4B,address,command);
		if(unlikely((r=spi_write(data->spi,command,command_len))!=0||
			(r=w25q_wait_ready(data,W25Q_ERASE_TIMEOUT_MS))!=0))break;
	}
	mutex_unlock(&data->lock);
	return r;
}

mtd_info*w25q_get_mtd(spi_device*spi){
	w25q_data*data=w25q_get(spi);
	return data?&data->mtd:NULL;
}

static int w25q_probe(spi_device*spi,const spi_device_id*id){
	uint8_t command=W25Q_CMD_READ_ID,jedec[3];
	const w25q_chip*chip;
	w25q_data*data;
	fdt tree;
	uint32_t id_value;
	int r;
	(void)id;
	if(unlikely(!spi||spi->data))RET(EINVAL);
	if(unlikely((r=spi_write_then_read(spi,&command,1,jedec,sizeof(jedec)))!=0))return r;
	id_value=((uint32_t)jedec[0]<<16)|((uint32_t)jedec[1]<<8)|jedec[2];
	if(unlikely(!(chip=w25q_find_chip(id_value))))RET(ENODEV);
	if(unlikely(!(data=zalloc(sizeof(*data)))))RET(ENOMEM);
	data->spi=spi,data->chip=chip,data->address_width=chip->size>UINT64_C(16)*1024*1024?4:3;
	if(snprintf(data->name,sizeof(data->name),"w25q-%d.%u",
		spi->controller->bus_num,spi->chip_select)<=0){free(data);RET(EINVAL);}
	mutex_init(&data->lock,data->name);
	data->mtd.name=data->name;
	data->mtd.type=MTD_NORFLASH;
	data->mtd.flags=MTD_WRITEABLE|MTD_BIT_WRITEABLE;
	data->mtd.size=chip->size;
	data->mtd.erasesize=W25Q_SECTOR_SIZE;
	data->mtd.writesize=1;
	data->mtd.dev=spi->controller->dev;
	data->mtd.priv=data;
	data->mtd._read=w25q_mtd_read;
	data->mtd._write=w25q_mtd_write;
	data->mtd._erase=w25q_mtd_erase;
	spi->data=data;
	if(unlikely((r=mtd_register(&data->mtd))!=0))goto fail;
	tree=of_node_get_fdt(&spi->of_node);
	if(tree&&unlikely((r=mtd_parse_fixed_partitions(&data->mtd,&spi->of_node))!=0)){
		int cleanup=mtd_del_partitions(&data->mtd);
		if(!cleanup)cleanup=mtd_unregister(&data->mtd);
		if(cleanup){
			spi->data=NULL,data->removed=true,data->spi=NULL;
			log_warn("keep failed %s state because MTD rollback failed: %s",
				data->name,strerror(cleanup));
			return r;
		}
		goto fail;
	}
	log_info("%s at SPI %d.%u: JEDEC %06x, %"FMT_H64" bytes",
		chip->model,spi->controller->bus_num,spi->chip_select,id_value,chip->size);
	return 0;
fail:
	spi->data=NULL;
	free(data);
	return r;
}

static void w25q_remove(spi_device*spi){
	w25q_data*data;
	int r;
	if(!spi||(data=spi->data)==NULL)return;
	spi->data=NULL,data->removed=true,data->spi=NULL;
	r=mtd_del_partitions(&data->mtd);
	if(!r)r=mtd_unregister(&data->mtd);
	if(r){
		log_warn("keep removed %s state because MTD teardown failed: %s",
			data->name,strerror(r));
		return;
	}
	free(data);
}

static const spi_device_id w25q_ids[]={
	{.name="w25q"},{.name="w25q40"},{.name="w25q80"},{.name="w25q16"},
	{.name="w25q32"},{.name="w25q64"},{.name="w25q128"},
	{.name="w25q256"},{.name="w25q512"},{.name="spi-nor"},{}
};

static const of_match w25q_of_matches[]={
	{.compatible="jedec,spi-nor"},{.compatible="winbond,w25q40"},
	{.compatible="winbond,w25q80"},
	{.compatible="winbond,w25q16"},{.compatible="winbond,w25q32"},
	{.compatible="winbond,w25q64"},{.compatible="winbond,w25q128"},
	{.compatible="winbond,w25q256"},{.compatible="winbond,w25q512"},{}
};

static spi_driver w25q_driver={
	.name="w25q",
	.id_table=w25q_ids,
	.of_match_table=w25q_of_matches,
	.probe=w25q_probe,
	.remove=w25q_remove,
};

int w25q_register_driver(void){
	if(w25q_driver.registered)return 0;
	return spi_register_driver(&w25q_driver);
}

int w25q_unregister_driver(void){
	if(!w25q_driver.registered)return 0;
	return spi_unregister_driver(&w25q_driver);
}

static void w25q_init(void){
	int r=w25q_register_driver();
	if(r&&r!=EEXIST)log_warn("failed to register W25Q driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(w25q_init);
