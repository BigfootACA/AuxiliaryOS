/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synchronous PIO ESP core shared by the small PCI ESP frontends. */

#define TAG "esp-pio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include "esp-protocol.h"

static bool esp_is_online(esp_pio_host*h){
	return h&&__atomic_load_n(&h->online,__ATOMIC_ACQUIRE);
}

static uint8_t esp_read(esp_pio_host*h,unsigned reg){
	return mmio_read8((uint8_t*)h->base+reg*4U);
}

static void esp_write(esp_pio_host*h,unsigned reg,uint8_t value){
	mmio_write8((uint8_t*)h->base+reg*4U,value);
}

static void esp_command(esp_pio_host*h,uint8_t command){
	esp_write(h,ESP_CMD,command);
}

static void esp_flush(esp_pio_host*h){
	esp_command(h,ESP_CMD_FLUSH);
}

void esp_pio_stop(esp_pio_host*h){
	if(!h||!h->base)return;
	esp_flush(h);
	esp_command(h,ESP_CMD_RC);
}

static void esp_set_count(esp_pio_host*h,size_t count){
	esp_write(h,ESP_TCLOW,(uint8_t)count);
	esp_write(h,ESP_TCMED,(uint8_t)(count>>8));
	esp_write(h,ESP_TCHI,(uint8_t)(count>>16));
}

static int esp_wait_interrupt(
	esp_pio_host*h,uint8_t*status,uint8_t*interrupt
){
	uint64_t deadline=0;
	unsigned long spins=100000000UL;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+ESP_POLL_TIMEOUT_MS;
	for(;;){
		uint8_t value=esp_read(h,ESP_STATUS);
		if(value&ESP_STAT_INTR){
			*status=value,*interrupt=esp_read(h,ESP_INTRPT);
			return 0;
		}
		if(deadline&&timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		if(!deadline&&!spins--)RET(ETIMEDOUT);
		if(sched_is_enabled()&&timer_is_initialized())task_yield();
		else cpu_relax();
	}
}

static int esp_reset(esp_pio_host*h){
	uint8_t status,interrupt;
	if(unlikely(!h||!h->base))RET(EINVAL);
	esp_command(h,ESP_CMD_RC);
	usleep(1000);
	esp_write(h,ESP_CFG1,ESP_CONFIG1_PENABLE|ESP_BUS_ID);
	esp_write(h,ESP_CFG2,ESP_CONFIG2_REGPARITY|ESP_CONFIG2_SCSI2ENAB|ESP_CONFIG2_FENAB);
	esp_write(h,ESP_CFG3,0);
	esp_write(h,ESP_CFG4,ESP_CONFIG4_RADE|ESP_CONFIG4_RAE);
	esp_flush(h);
	esp_command(h,ESP_CMD_NULL);
	status=esp_read(h,ESP_STATUS),interrupt=esp_read(h,ESP_INTRPT);
	(void)status,(void)interrupt;
	return 0;
}

static int esp_transfer(
	esp_pio_host*h,void*data,size_t count,bool device_to_host,
	size_t*transferred
){
	uint8_t status,interrupt;
	size_t done=0;
	if(unlikely(count>ESP_FIFO_SIZE))RET(E2BIG);
	esp_set_count(h,count);
	if(!device_to_host){
		const uint8_t*source=data;
		for(size_t i=0;i<count;i++)esp_write(h,ESP_FDATA,source[i]);
	}
	esp_command(h,ESP_CMD_TI);
	CHKRET(esp_wait_interrupt(h,&status,&interrupt));
	if(interrupt& (ESP_INTR_SR|ESP_INTR_IC))RET(EIO);
	if(device_to_host){
		done=esp_read(h,ESP_FFLAGS)&ESP_FF_FBYTES;
		if(done>count)done=count;
		for(size_t i=0;i<done;i++)((uint8_t*)data)[i]=esp_read(h,ESP_FDATA);
	}
	if(transferred)*transferred=device_to_host?done:count;
	return 0;
}

static int esp_finish_status(esp_pio_host*h,scsi_command*command,int*result){
	uint8_t status,interrupt,scsi_status,message=0xffU;
	size_t count=0;
	int r;
	esp_flush(h);
	esp_command(h,ESP_CMD_ICCSEQ);
	CHKRET(esp_wait_interrupt(h,&status,&interrupt));
	if(interrupt&(ESP_INTR_SR|ESP_INTR_IC))RET(EIO);
	count=esp_read(h,ESP_FFLAGS)&ESP_FF_FBYTES;
	scsi_status=count?esp_read(h,ESP_FDATA):0xffU;
	if(count>1)message=esp_read(h,ESP_FDATA);
	esp_command(h,ESP_CMD_MOK);
	r=esp_wait_interrupt(h,&status,&interrupt);
	esp_command(h,ESP_CMD_ESEL);
	if(r)return r;
	if(interrupt&(ESP_INTR_SR|ESP_INTR_IC)||!(interrupt&ESP_INTR_DC))RET(EIO);
	if(message!=ESP_MSG_COMMAND_COMPLETE)RET(EPROTO);
	command->status=scsi_status;
	if(result)*result=scsi_status?EIO:0;
	return scsi_status?EIO:0;
}

int esp_pio_queuecommand(scsi_command*command){
	esp_pio_host*h;
	uint8_t status,interrupt,phase;
	size_t offset=0,transferred,chunk,cdb_offset,selection_length;
	uint8_t identify,cdb[SCSI_MAX_CDB_SIZE+1];
	bool select_stopped;
	int result=EIO,r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	h=command->device->host->hostdata;
	if(unlikely(!h))return EINVAL;
	if(unlikely(!esp_is_online(h)))return ENODEV;
	if(unlikely(command->device->target>=8||command->device->lun>=8||
		!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||
		(command->data_len&&!command->data)||
		(command->direction==SCSI_DATA_NONE&&command->data_len)||
		command->direction>SCSI_DATA_FROM_DEVICE))return EINVAL;
	if(command->data_len>UINT32_MAX)return E2BIG;
	if((r=mutex_lock(&h->command_lock))!=0)return r;
	if(unlikely(!esp_is_online(h))){
		mutex_unlock(&h->command_lock);
		return ENODEV;
	}
	identify=(uint8_t)(0x80U|(command->device->lun&7U));
	cdb[0]=identify;
	memcpy(cdb+1,command->cdb,command->cdb_len);
	select_stopped=command->cdb_len!=6U&&command->cdb_len!=10U&&command->cdb_len!=12U;
	selection_length=select_stopped?1U:command->cdb_len+1U;
	cdb_offset=select_stopped?0U:command->cdb_len;
	command->resid=command->data_len;
	esp_flush(h);
	esp_write(h,ESP_BUSID,(uint8_t)command->device->target);
	for(size_t i=0;i<selection_length;i++)esp_write(h,ESP_FDATA,cdb[i]);
	esp_command(h,select_stopped?ESP_CMD_SELAS:ESP_CMD_SELA);
	if((r=esp_wait_interrupt(h,&status,&interrupt))!=0)goto done;
	if(interrupt&ESP_INTR_DC){r=ENODEV;goto done;}
	if(interrupt&(ESP_INTR_SR|ESP_INTR_IC)||!(interrupt&(ESP_INTR_FDONE|ESP_INTR_BSERV))){r=EIO;goto done;}
	for(;;){
		phase=status&ESP_STAT_PMASK;
		if(phase==ESP_PHASE_DATA_OUT||phase==ESP_PHASE_DATA_IN){
			scsi_data_direction expected=phase==ESP_PHASE_DATA_IN?SCSI_DATA_FROM_DEVICE:SCSI_DATA_TO_DEVICE;
			if(command->direction!=expected){r=EPROTO;goto done;}
			if(offset>=command->data_len){r=EIO;goto done;}
			chunk=MIN(command->data_len-offset,(size_t)ESP_FIFO_SIZE);
			transferred=0;
			r=esp_transfer(h,(uint8_t*)command->data+offset,chunk,phase==ESP_PHASE_DATA_IN,&transferred);
			if(r)goto done;
			if(!transferred||transferred>chunk){r=EIO;goto done;}
			offset+=transferred,command->resid=command->data_len-offset;
			status=esp_read(h,ESP_STATUS);
			continue;
		}
		if(phase==ESP_PHASE_STATUS){
			r=esp_finish_status(h,command,&result);
			if(!r)r=result;
			goto done;
		}
		if(phase==ESP_PHASE_MSG_IN){
			if(esp_read(h,ESP_FFLAGS)&ESP_FF_FBYTES)(void)esp_read(h,ESP_FDATA);
			esp_command(h,ESP_CMD_MOK);
			if((r=esp_wait_interrupt(h,&status,&interrupt))!=0)goto done;
			continue;
		}
		if(phase==ESP_PHASE_MSG_OUT){
			if(select_stopped){
				esp_command(h,ESP_CMD_TI);
				if((r=esp_wait_interrupt(h,&status,&interrupt))!=0)goto done;
				select_stopped=false;
				continue;
			}
			esp_flush(h),esp_write(h,ESP_FDATA,0),esp_command(h,ESP_CMD_TI);
			if((r=esp_wait_interrupt(h,&status,&interrupt))!=0)goto done;
			continue;
		}
		if(phase==ESP_PHASE_COMMAND){
			if(cdb_offset>=command->cdb_len){r=EPROTO;goto done;}
			chunk=MIN(command->cdb_len-cdb_offset,(size_t)ESP_FIFO_SIZE);
			esp_flush(h);
			for(size_t i=0;i<chunk;i++)esp_write(h,ESP_FDATA,command->cdb[cdb_offset+i]);
			cdb_offset+=chunk;
			esp_set_count(h,chunk);
			esp_command(h,ESP_CMD_TI);
			if((r=esp_wait_interrupt(h,&status,&interrupt))!=0)goto done;
			continue;
		}
		if(interrupt&ESP_INTR_DC){r=ENODEV;goto done;}
		r=EIO;
		goto done;
	}
done:
	command->result=r;
	mutex_unlock(&h->command_lock);
	return 0;
}

int esp_pio_host_reset(scsi_host*host){
	esp_pio_host*h=host?host->hostdata:NULL;
	int r;
	if(!h)return EINVAL;
	if(!esp_is_online(h))return ENODEV;
	if((r=mutex_lock(&h->command_lock))!=0)return r;
	if(esp_is_online(h))r=esp_reset(h);
	else r=ENODEV;
	mutex_unlock(&h->command_lock);
	return r;
}
