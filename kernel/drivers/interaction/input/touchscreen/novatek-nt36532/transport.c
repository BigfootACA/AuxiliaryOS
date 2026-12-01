/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36532 SPI transport and controller discovery. */

#define TAG "novatek-nt36532"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include "novatek-nt36532.h"

#define NVT_SPI_WRITE_MASK(a) ((a)|BIT(7))
#define NVT_SPI_READ_MASK(a)  ((a)&0x7fU)

uint32_t nvt_get_le32(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|((uint32_t)data[2]<<16)|((uint32_t)data[3]<<24);
}

uint16_t nvt_get_le16(const uint8_t*data){
	return (uint16_t)((uint16_t)data[0]|(uint16_t)((uint16_t)data[1]<<8));
}

int nvt_spi_write_raw(nvt_ts*ts,uint8_t*buffer,size_t length){
	spi_transfer transfer={.tx_buf=buffer,.len=length};
	buffer[0]=NVT_SPI_WRITE_MASK(buffer[0]);
	return spi_sync_transfer(ts->spi,&transfer,1);
}

int nvt_spi_write(nvt_ts*ts,uint8_t offset,const uint8_t*data,size_t count){
	if(unlikely(count+1U>NVT_XFER_LEN))return EINVAL;
	ts->tx_buf[0]=offset;
	if(count)memcpy(ts->tx_buf+1U,data,count);
	return nvt_spi_write_raw(ts,ts->tx_buf,count+1U);
}

int nvt_spi_read(nvt_ts*ts,uint8_t offset,uint8_t*data,size_t count){
	spi_transfer transfer;
	size_t length=count+1U+NVT_DUMMY_BYTES;
	int r;
	if(unlikely(length>NVT_XFER_LEN||(!data&&count)))return EINVAL;
	memzero(ts->tx_buf,length);
	ts->tx_buf[0]=NVT_SPI_READ_MASK(offset);
	transfer=(spi_transfer){
		.tx_buf=ts->tx_buf,
		.rx_buf=ts->rx_buf,
		.len=length,
	};
	if((r=spi_sync_transfer(ts->spi,&transfer,1))!=0)return r;
	if(count)memcpy(data,ts->rx_buf+1U+NVT_DUMMY_BYTES,count);
	return 0;
}

int nvt_set_page(nvt_ts*ts,uint32_t address){
	uint8_t page[]={(uint8_t)(address>>15),(uint8_t)(address>>7)};
	return nvt_spi_write(ts,NVT_PAGE_SET_CMD,page,sizeof(page));
}

int nvt_write_addr(nvt_ts*ts,uint32_t address,uint8_t value){
	int r=nvt_set_page(ts,address);
	if(r)return r;
	return nvt_spi_write(ts,(uint8_t)(address&0x7fU),&value,1);
}

int nvt_read_addr(nvt_ts*ts,uint32_t address,uint8_t*data,size_t count){
	int r=nvt_set_page(ts,address);
	if(r)return r;
	return nvt_spi_read(ts,(uint8_t)(address&0x7fU),data,count);
}

/*
 * A firmware command is written to the host command byte, which the firmware
 * clears once it has taken the command. Written again only if something other
 * than the pending command shows there.
 */
int nvt_command(nvt_ts*ts,uint8_t command,uint16_t parameter){
	uint8_t data[]={NVT_CMD_PREFIX,command,0,(uint8_t)parameter,(uint8_t)(parameter>>8)};
	uint32_t address=ts->event_buf|NVT_EVENT_MAP_HOST_CMD;
	uint8_t state=0;
	int r;
	for(unsigned i=0;i<NVT_CMD_TRIES;i++){
		if(state!=data[0]){
			if((r=nvt_set_page(ts,address))!=0)return r;
			if((r=nvt_spi_write(ts,(uint8_t)(address&0x7fU),data,sizeof(data)))!=0)return r;
		}
		usleep(NVT_CMD_POLL_US);
		if((r=nvt_read_addr(ts,address,&state,1))!=0)return r;
		if(!state)return 0;
	}
	return ETIMEDOUT;
}

int nvt_bootloader_reset(nvt_ts*ts){
	int r=nvt_write_addr(ts,NVT_SWRST_SIF_ADDR,NVT_CMD_BOOTLOADER_RESET);
	if(!r)usleep(5000);
	return r;
}

int nvt_detect_cascade(nvt_ts*ts){
	uint8_t value;
	int r=nvt_read_addr(ts,NVT_ENB_CASC_ADDR,&value,1);
	if(r)return r;
	ts->cascade=!(value&NVT_ENB_CASC_SINGLE);
	ts->event_buf=ts->cascade?NVT_EVENT_BUF_ADDR_CASCADE:NVT_EVENT_BUF_ADDR_SINGLE;
	dev_dbg(&ts->dev,"%s die, event buffer %#x",ts->cascade?"cascaded":"single",ts->event_buf);
	return 0;
}

int nvt_check_chip_id(nvt_ts*ts){
	static const uint8_t expected[]={0x32,0x65,0x03};
	uint8_t id[6];
	const char*step;
	int r=ENODEV;
	for(unsigned i=0;i<5U;i++){
		memzero(id,sizeof(id));
		step="bootloader reset";
		r=nvt_bootloader_reset(ts);
		if(r)goto retry;
		step="trim page";
		r=nvt_set_page(ts,NVT_CHIP_VER_TRIM_ADDR);
		if(r)goto retry;
		step="trim write";
		r=nvt_spi_write(ts,NVT_CHIP_VER_TRIM_ADDR&0x7fU,id,sizeof(id));
		if(r)goto retry;
		step="trim read";
		r=nvt_spi_read(ts,NVT_CHIP_VER_TRIM_ADDR&0x7fU,id,sizeof(id));
		if(r)goto retry;
		if(!memcmp(id+3U,expected,sizeof(expected)))return 0;
		r=ENODEV;
		step="trim signature";
retry:
		if(r!=EIO&&r!=ETIMEDOUT&&r!=ENODEV)return r;
		dev_debug(&ts->dev,"chip identification attempt %u/5 at %s: %s (ID %02x %02x %02x)",
			i+1U,step,strerror(r),id[3],id[4],id[5]);
		/* TDDI may still be settling after its linked panel was prepared. */
		if(i+1U<5U)msleep(10);
	}
	return r;
}

int nvt_get_fw_info(nvt_ts*ts){
	uint8_t buffer[38];
	int r;
	for(unsigned i=0;i<3U;i++){
		if((r=nvt_read_addr(ts,ts->event_buf|NVT_EVENT_MAP_FWINFO,buffer,sizeof(buffer)))!=0)return r;
		if((buffer[0]+buffer[1])!=0xffU)continue;
		if(!buffer[2]||buffer[2]>NVT_MAX_COLS||!buffer[3]||buffer[3]>NVT_MAX_ROWS)return EINVAL;
		ts->cols=buffer[2];
		ts->rows=buffer[3];
		dev_dbg(&ts->dev,"firmware %u grid %ux%u pid %#x",buffer[0],ts->cols,ts->rows,nvt_get_le16(buffer+34U));
		return 0;
	}
	return EIO;
}

int nvt_read_raw_frame(nvt_ts*ts,size_t count){
	spi_transfer transfer;
	uint32_t address=ts->event_buf+NVT_EVENT_BUF_LEN;
	size_t length=count+1U+NVT_DUMMY_BYTES;
	int r;
	if(length>NVT_FRAME_BUF_LEN)return EINVAL;
	if((r=nvt_set_page(ts,address))!=0)return r;
	memzero(ts->frame_tx,length);
	ts->frame_tx[0]=NVT_SPI_READ_MASK(address);
	transfer=(spi_transfer){
		.tx_buf=ts->frame_tx,
		.rx_buf=ts->frame_rx,
		.len=length,
	};
	return spi_sync_transfer(ts->spi,&transfer,1);
}
