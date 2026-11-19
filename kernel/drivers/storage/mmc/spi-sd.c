/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SD cards connected through the SPI protocol. */

#define TAG "mmc-spi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/connections/spi.h>
#include<kernel/storage/block.h>
#include<kernel/storage/mmc.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<sys/stat.h>

#define MMC_SPI_MAJOR 179U
#define MMC_SPI_BLOCK_SIZE 512U
#define MMC_SPI_MAX_TOKEN_MS 3000U
#define MMC_SPI_INIT_RETRIES 100U

#define SD_CMD0 0U
#define SD_CMD8 8U
#define SD_CMD9 9U
#define SD_CMD16 16U
#define SD_CMD17 17U
#define SD_CMD24 24U
#define SD_CMD41 41U
#define SD_CMD55 55U
#define SD_CMD58 58U

#define SD_R1_IDLE BIT(0)
#define SD_R1_ILLEGAL BIT(2)
#define SD_DATA_TOKEN 0xfeU
#define SD_WRITE_TOKEN 0xfeU

typedef struct mmc_spi_sd mmc_spi_sd;

struct mmc_spi_sd{
	spi_device*spi;
	mmc_host host;
	mmc_card*card;
	request_queue queue;
	gendisk disk;
	mutex lock;
	uint8_t*block;
	uint32_t speed_hz;
	unsigned minor;
	bool high_capacity;
	bool registered_disk;
};

static spinlock mmc_spi_minor_lock=spinlock_initiator;
static unsigned mmc_spi_next_minor;

static int sd_spi_read(mmc_spi_sd*sd,void*buffer,size_t length){
	uint8_t clocks[MMC_SPI_BLOCK_SIZE+35U];
	spi_transfer transfer={
		.tx_buf=clocks,
		.rx_buf=buffer,
		.len=length,
		.speed_hz=sd->speed_hz,
	};
	if(length>sizeof(clocks))return E2BIG;
	memset(clocks,0xff,length);
	return spi_sync_transfer(sd->spi,&transfer,1);
}

static int sd_spi_write(mmc_spi_sd*sd,const void*buffer,size_t length){
	spi_transfer transfer={
		.tx_buf=buffer,
		.len=length,
		.speed_hz=sd->speed_hz,
	};
	return spi_sync_transfer(sd->spi,&transfer,1);
}

static int sd_spi_write_then_read(
	mmc_spi_sd*sd,const void*output,size_t output_len,void*input,size_t input_len
){
	uint8_t clocks[MMC_SPI_BLOCK_SIZE+35U];
	spi_transfer transfers[2]={
		{
			.tx_buf=output,
			.len=output_len,
			.speed_hz=sd->speed_hz,
		},{
			.tx_buf=clocks,
			.rx_buf=input,
			.len=input_len,
			.speed_hz=sd->speed_hz,
		},
	};
	if(input_len>sizeof(clocks))return E2BIG;
	memset(clocks,0xff,input_len);
	return spi_sync_transfer(sd->spi,transfers,ARRAY_SIZE(transfers));
}

static int sd_read_byte(mmc_spi_sd*sd,uint8_t*value){
	return sd_spi_read(sd,value,1);
}

static int sd_wait_non_ff(mmc_spi_sd*sd,uint8_t*value,unsigned timeout_ms){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+timeout_ms:0;
	unsigned spins=1000000U;
	int r;
	for(;;){
		r=sd_read_byte(sd,value);
		if(r)return r;
		if(*value!=0xff)return 0;
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))
			return ETIMEDOUT;
		task_yield();
	}
}

static int sd_command(
	mmc_spi_sd*sd,unsigned opcode,uint32_t argument,uint8_t crc,
	uint8_t*response,unsigned response_len
){
	uint8_t command[6],first;
	unsigned i;
	int r;
	if(!sd||!sd->spi||!response||!response_len)return EINVAL;
	command[0]=(uint8_t)(0x40U|opcode);
	command[1]=(uint8_t)(argument>>24);
	command[2]=(uint8_t)(argument>>16);
	command[3]=(uint8_t)(argument>>8);
	command[4]=(uint8_t)argument;
	command[5]=(uint8_t)(crc|1U);
	r=sd_spi_write_then_read(sd,command,sizeof(command),&first,1);
	if(r)return r;
	if(first==0xff){
		r=sd_wait_non_ff(sd,&first,MMC_SPI_MAX_TOKEN_MS);
		if(r)return r;
	}
	response[0]=first;
	for(i=1;i<response_len;i++){
		r=sd_read_byte(sd,response+i);
		if(r)return r;
	}
	return 0;
}

static int sd_wait_ready(mmc_spi_sd*sd){
	uint8_t value;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+MMC_SPI_MAX_TOKEN_MS:0;
	unsigned spins=1000000U;
	int r;
	for(;;){
		if((r=sd_read_byte(sd,&value))!=0)return r;
		if(value==0xff)return 0;
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))
			return ETIMEDOUT;
		task_yield();
	}
}

static int sd_read_command_data(
	mmc_spi_sd*sd,unsigned opcode,uint32_t argument,uint8_t crc,
	void*buffer,size_t length
){
	uint8_t command[6];
	uint8_t clocks[MMC_SPI_BLOCK_SIZE+35U];
	uint8_t stream[MMC_SPI_BLOCK_SIZE+35U];
	spi_transfer transfers[2];
	size_t i,token=0;
	int r;
	if(!sd||!buffer||!length||length>MMC_SPI_BLOCK_SIZE)return EINVAL;
	command[0]=(uint8_t)(0x40U|opcode);
	command[1]=(uint8_t)(argument>>24);
	command[2]=(uint8_t)(argument>>16);
	command[3]=(uint8_t)(argument>>8);
	command[4]=(uint8_t)argument;
	command[5]=(uint8_t)(crc|1U);
	memzero(stream,sizeof(stream));
	memset(clocks,0xff,length+35U);
	transfers[0]=(spi_transfer){
		.tx_buf=command,
		.len=sizeof(command),
		.speed_hz=sd->speed_hz,
	};
	transfers[1]=(spi_transfer){
		.tx_buf=clocks,
		.rx_buf=stream,
		.len=length+35U,
		.speed_hz=sd->speed_hz,
	};
	if((r=spi_sync_transfer(sd->spi,transfers,ARRAY_SIZE(transfers)))!=0)return r;
	if(stream[0])return EIO;
	for(i=1;i<33U;i++)
		if(stream[i]==SD_DATA_TOKEN){
			token=i;
			break;
		}
	if(!token||token+1U+length+2U>length+35U)return ETIMEDOUT;
	memcpy(buffer,stream+token+1U,length);
	return 0;
}

static int sd_read_csd(mmc_spi_sd*sd,uint8_t csd[16]){
	return sd_read_command_data(sd,SD_CMD9,0,0x01,csd,16);
}

static int sd_set_block_length(mmc_spi_sd*sd){
	uint8_t response[1];
	int r=sd_command(sd,SD_CMD16,MMC_SPI_BLOCK_SIZE,0x01,response,sizeof(response));
	if(r)return r;
	return response[0]?EIO:0;
}

static int sd_read_block(mmc_spi_sd*sd,uint64_t block,void*buffer){
	uint32_t argument;
	if(block>UINT32_MAX)return EOVERFLOW;
	if(!sd->high_capacity&&block>UINT32_MAX/MMC_SPI_BLOCK_SIZE)return EOVERFLOW;
	argument=(uint32_t)(sd->high_capacity?block:block*MMC_SPI_BLOCK_SIZE);
	return sd_read_command_data(sd,SD_CMD17,argument,0x01,buffer,MMC_SPI_BLOCK_SIZE);
}

static int sd_write_block(mmc_spi_sd*sd,uint64_t block,const void*buffer){
	uint8_t response[1],token_and_data[MMC_SPI_BLOCK_SIZE+3U];
	uint32_t argument;
	int r;
	if(block>UINT32_MAX)return EOVERFLOW;
	if(!sd->high_capacity&&block>UINT32_MAX/MMC_SPI_BLOCK_SIZE)return EOVERFLOW;
	argument=(uint32_t)(sd->high_capacity?block:block*MMC_SPI_BLOCK_SIZE);
	r=sd_command(sd,SD_CMD24,argument,0x01,response,sizeof(response));
	if(r)return r;
	if(response[0])return EIO;
	token_and_data[0]=SD_WRITE_TOKEN;
	memcpy(token_and_data+1,buffer,MMC_SPI_BLOCK_SIZE);
	token_and_data[MMC_SPI_BLOCK_SIZE+1U]=0xff;
	token_and_data[MMC_SPI_BLOCK_SIZE+2U]=0xff;
	if((r=sd_spi_write(sd,token_and_data,sizeof(token_and_data)))!=0)return r;
	if((r=sd_read_byte(sd,response))!=0)return r;
	if((response[0]&0x1fU)!=0x05U)return EIO;
	return sd_wait_ready(sd);
}

static int sd_host_request(mmc_host*host,mmc_request*request){
	mmc_spi_sd*sd;
	mmc_data*data;
	int r=0;
	if(!host||!request||!request->cmd){
		if(request&&request->cmd)request->cmd->error=EINVAL;
		if(request&&request->done)request->done(request);
		return 0;
	}
	sd=host->card?host->card->priv:NULL;
	data=request->data;
	if(!sd||!data||data->blocks!=1U||data->blksz!=MMC_SPI_BLOCK_SIZE||!data->buf){
		r=EINVAL;
		goto complete;
	}
	if((r=mutex_lock(&sd->lock))!=0)goto complete;
	if(request->cmd->opcode==SD_CMD17&&!(data->flags&MMC_DATA_READ))r=EINVAL;
	else if(request->cmd->opcode==SD_CMD24&&!(data->flags&MMC_DATA_WRITE))r=EINVAL;
	else if(request->cmd->opcode==SD_CMD17)r=sd_read_block(sd,request->cmd->arg,data->buf);
	else if(request->cmd->opcode==SD_CMD24)r=sd_write_block(sd,request->cmd->arg,data->buf);
	else r=ENOTSUP;
	mutex_unlock(&sd->lock);
complete:
	if(r){
		request->cmd->error=r;
		if(data)data->error=r;
	}
	if(request->done)request->done(request);
	return 0;
}

static int sd_set_ios(mmc_host*host,unsigned clock,unsigned width,bool power){
	(void)host;
	(void)clock;
	(void)width;
	(void)power;
	return 0;
}

static const mmc_host_ops sd_host_ops={
	.request=sd_host_request,
	.set_ios=sd_set_ios,
};

static void sd_copy_from_bio(bio*bio,void*buffer,size_t offset,size_t length){
	size_t pos=0,done=0,i;
	for(i=0;i<bio->vec_count&&done<length;i++){
		size_t skip,part;
		if(offset>=pos+bio->vecs[i].len){
			pos+=bio->vecs[i].len;
			continue;
		}
		skip=offset>pos?offset-pos:0;
		part=MIN(length-done,bio->vecs[i].len-skip);
		memcpy((uint8_t*)buffer+done,(uint8_t*)bio_vec_data(&bio->vecs[i])+skip,part);
		done+=part,pos+=bio->vecs[i].len,offset=pos;
	}
}

static void sd_copy_to_bio(bio*bio,const void*buffer,size_t offset,size_t length){
	size_t pos=0,done=0,i;
	for(i=0;i<bio->vec_count&&done<length;i++){
		size_t skip,part;
		if(offset>=pos+bio->vecs[i].len){
			pos+=bio->vecs[i].len;
			continue;
		}
		skip=offset>pos?offset-pos:0;
		part=MIN(length-done,bio->vecs[i].len-skip);
		memcpy((uint8_t*)bio_vec_data(&bio->vecs[i])+skip,(uint8_t*)buffer+done,part);
		done+=part,pos+=bio->vecs[i].len,offset=pos;
	}
}

static int sd_disk_submit(gendisk*disk,bio*bio){
	mmc_spi_sd*sd=disk?disk->private:NULL;
	uint64_t block=bio?bio->sector:0;
	size_t offset=0;
	unsigned blocks;
	int r=0;
	if(!sd||!bio||bio->bytes%MMC_SPI_BLOCK_SIZE)return EINVAL;
	if(bio->bytes/MMC_SPI_BLOCK_SIZE>UINT_MAX)return E2BIG;
	blocks=(unsigned)(bio->bytes/MMC_SPI_BLOCK_SIZE);
	if(!blocks)return EINVAL;
	while(blocks--){
		if(bio->op==BIO_WRITE)sd_copy_from_bio(bio,sd->block,offset,MMC_SPI_BLOCK_SIZE);
		if(bio->op==BIO_WRITE)r=mmc_write_blocks(sd->card,block,1,sd->block);
		else r=mmc_read_blocks(sd->card,block,1,sd->block);
		if(!r&&bio->op==BIO_READ)sd_copy_to_bio(bio,sd->block,offset,MMC_SPI_BLOCK_SIZE);
		if(r)break;
		block++,offset+=MMC_SPI_BLOCK_SIZE;
	}
	bio_endio(bio,r);
	return 0;
}

static int sd_disk_flush(gendisk*disk){
	(void)disk;
	return 0;
}

static const block_device_operations sd_disk_ops={
	.submit=sd_disk_submit,
	.flush=sd_disk_flush,
};

static int sd_capacity(const uint8_t csd[16],uint64_t*sectors){
	uint64_t count,block_size;
	unsigned structure,read_len,multiplier;
	if(!csd||!sectors)return EINVAL;
	structure=csd[0]>>6;
	if(structure==1U){
		count=((uint64_t)(csd[7]&0x3fU)<<16)|((uint64_t)csd[8]<<8)|csd[9];
		if(count>UINT64_MAX/1024U-1U)return EOVERFLOW;
		*sectors=(count+1U)*1024U;
		return *sectors?0:EIO;
	}
	if(structure!=0U)return ENOTSUP;
	read_len=csd[5]&0x0fU;
	if(read_len>=63U)return EINVAL;
	count=((uint64_t)(csd[6]&3U)<<10)|((uint64_t)csd[7]<<2)|((csd[8]>>6)&3U);
	multiplier=((csd[9]&3U)<<1)|((csd[10]>>7)&1U);
	block_size=UINT64_C(1)<<read_len;
	if(multiplier>30U||count==UINT64_MAX)return EOVERFLOW;
	count=(count+1U)<<(multiplier+2U);
	if(block_size>UINT64_MAX/count)return EOVERFLOW;
	*sectors=(count*block_size)/MMC_SPI_BLOCK_SIZE;
	return *sectors?0:EIO;
}

static int sd_card_init(mmc_spi_sd*sd){
	uint8_t idle[10],response[5],ocr[4],csd[16];
	uint64_t sectors;
	unsigned i;
	bool version2;
	int r;
	memset(idle,0xff,sizeof(idle));
	sd->speed_hz=MIN(sd->spi->max_speed_hz,400000U);
	if(sd->spi->controller->min_speed_hz)
		sd->speed_hz=MAX(sd->speed_hz,sd->spi->controller->min_speed_hz);
	if((r=sd_spi_write(sd,idle,sizeof(idle)))!=0)return r;
	for(i=0;i<MMC_SPI_INIT_RETRIES;i++){
		r=sd_command(sd,SD_CMD0,0,0x95,response,1);
		if(!r&&(response[0]&SD_R1_IDLE))break;
		task_msleep(1);
	}
	if(i==MMC_SPI_INIT_RETRIES)return ETIMEDOUT;
	r=sd_command(sd,SD_CMD8,0x1aa,0x87,response,5);
	if(r)return r;
	version2=!(response[0]&SD_R1_ILLEGAL);
	if(!(response[0]&SD_R1_ILLEGAL)&&
		(response[3]!=0x01U||response[4]!=0xaaU))return EPROTO;
	for(i=0;i<MMC_SPI_INIT_RETRIES*30U;i++){
		if((r=sd_command(sd,SD_CMD55,0,0x01,response,1))!=0)return r;
		if((r=sd_command(sd,SD_CMD41,version2?0x40000000U:0,0x01,response,1))!=0)return r;
		if(!(response[0]&SD_R1_IDLE))break;
		task_msleep(1);
	}
	if(i==MMC_SPI_INIT_RETRIES*30U)return ETIMEDOUT;
	if((r=sd_command(sd,SD_CMD58,0,0x01,response,5))!=0)return r;
	if(response[0])return EIO;
	memcpy(ocr,response+1,sizeof(ocr));
	sd->high_capacity=(ocr[0]&0x40U)!=0;
	if(!sd->high_capacity&&(r=sd_set_block_length(sd))!=0)return r;
	if((r=sd_read_csd(sd,csd))!=0)return r;
	if((r=sd_capacity(csd,&sectors))!=0)return r;
	sd->card->capacity=sectors;
	sd->card->block_size=MMC_SPI_BLOCK_SIZE;
	sd->host.max_blk_count=1;
	sd->speed_hz=sd->spi->max_speed_hz;
	return 0;
}

static int sd_probe(spi_device*spi,const spi_device_id*id){
	mmc_spi_sd*sd;
	uint64_t minor;
	int r;
	(void)id;
	if(!spi||spi->data)return EINVAL;
	if(spi->bits_per_word&&spi->bits_per_word!=8U)return ENOTSUP;
	if((spi->mode&(SPI_CPOL|SPI_CPHA))!=SPI_MODE_0&&
		(spi->mode&(SPI_CPOL|SPI_CPHA))!=SPI_MODE_3)return ENOTSUP;
	spi->bits_per_word=8;
	if((r=spi_setup(spi))!=0)return r;
	if(!(sd=zalloc(sizeof(*sd))))return ENOMEM;
	sd->spi=spi;
	sd->block=malloc(MMC_SPI_BLOCK_SIZE);
	if(!sd->block){
		free(sd);
		return ENOMEM;
	}
	mutex_init(&sd->lock,"mmc-spi");
	sd->host=(mmc_host){
		.name="mmc-spi",
		.dev=spi->controller->dev,
		.ops=&sd_host_ops,
		.f_min=400000,
		.f_max=spi->max_speed_hz,
		.max_blk_size=MMC_SPI_BLOCK_SIZE,
		.max_blk_count=1,
		.bus_width=1,
	};
	if((r=mmc_add_host(&sd->host))!=0)goto fail_block;
	if(!(sd->card=mmc_alloc_card(&sd->host))){
		r=ENOMEM;
		goto fail_host;
	}
	sd->card->priv=sd;
	if((r=sd_card_init(sd))!=0)goto fail_card;
	spinlock_lock(&mmc_spi_minor_lock);
	minor=mmc_spi_next_minor++;
	spinlock_unlock(&mmc_spi_minor_lock);
	if(minor>255U){
		r=ENOSPC;
		goto fail_card;
	}
	sd->minor=(unsigned)minor;
	blk_queue_init(&sd->queue);
	strlcpy(sd->disk.name,"mmcspi",sizeof(sd->disk.name));
	if(sd->minor)snprintf(sd->disk.name,sizeof(sd->disk.name),"mmcspi%u",sd->minor);
	sd->disk.dev=makedev(MMC_SPI_MAJOR,sd->minor);
	sd->disk.capacity=sd->card->capacity;
	sd->disk.logical_block_size=MMC_SPI_BLOCK_SIZE;
	sd->disk.queue=&sd->queue;
	sd->disk.ops=&sd_disk_ops;
	sd->disk.private=sd;
	if((r=add_disk(&sd->disk))!=0)goto fail_card;
	sd->registered_disk=true;
	spi->data=sd;
	log_info(
		"%s: SD card over SPI, %"FMT_U64" sectors%s",
		sd->disk.name,sd->card->capacity,sd->high_capacity?" (SDHC/SDXC)":""
	);
	return 0;
fail_card:
	mmc_free_card(sd->card);
	sd->card=NULL;
fail_host:
	(void)mmc_remove_host(&sd->host);
fail_block:
	free(sd->block);
	free(sd);
	return r;
}

static int sd_remove(spi_device*spi){
	mmc_spi_sd*sd=spi?spi->data:NULL;
	int r;
	if(!sd)return 0;
	if(sd->registered_disk&&(r=del_disk(&sd->disk))!=0)return r;
	sd->registered_disk=false;
	mmc_free_card(sd->card);
	sd->card=NULL;
	if(sd->host.registered&&(r=mmc_remove_host(&sd->host))!=0)return r;
	spi->data=NULL;
	free(sd->block);
	free(sd);
	return 0;
}

static const spi_device_id sd_ids[]={{.name="mmc-spi-slot"},{}};
static const of_match sd_of_matches[]={{.compatible="mmc-spi-slot"},{}};

static spi_driver sd_driver={
	.name="mmc-spi",
	.id_table=sd_ids,
	.of_match_table=sd_of_matches,
	.probe=sd_probe,
	.remove=sd_remove,
};

static void sd_init(void){
	int r=spi_register_driver(&sd_driver);
	if(r&&r!=EEXIST)log_warn("failed to register MMC SPI driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(sd_init);
