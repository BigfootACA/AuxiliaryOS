/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#include"scmi-smc.h"
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include<smccc.h>

static int scmi_status_to_errno(int32_t status){
	static const int errors[]={0,ENOTSUP,EINVAL,EACCES,ENOENT,ERANGE,EBUSY,ECOMM,EIO,EREMOTEIO,EPROTO};
	if(status==0)return 0;
	if(status<0&&(uint32_t)-status<ARRAY_SIZE(errors))return errors[-status];
	return EIO;
}

static int scmi_wait_channel(scmi_smc_data*data){
	uint64_t deadline=0;
	bool timed=timer_is_initialized();
	if(timed)deadline=timer_read_milliseconds()+SCMI_TIMEOUT_MS;
	for(unsigned spins=0;;spins++){
		uint32_t status=scmi_shmem_read32(data,SCMI_SHMEM_STATUS);
		if(status&SCMI_SHMEM_CHANNEL_ERROR)return EIO;
		if(status&SCMI_SHMEM_CHANNEL_FREE)return 0;
		if((timed&&timer_read_milliseconds()>=deadline)||(!timed&&spins>=10000000U))return ETIMEDOUT;
		cpu_relax();
	}
}

static int scmi_signal_channel(scmi_smc_data*data){
	arm_smccc_res result;
	uint32_t doorbell=0;
	int r;
	if(unlikely(!data))return EINVAL;
	if(data->transport_type==SCMI_TRANSPORT_MAILBOX){
		if(!data->mailbox_chans[0])return ENODEV;
		r=mbox_send_message_wait(data->mailbox_chans[0],&doorbell,sizeof(doorbell),SCMI_TIMEOUT_MS);
		return r<0?-r:r;
	}
	memzero(&result,sizeof(result));
	arm_smccc_smc(data->smc_id,data->parameter1,data->parameter2,0,0,0,0,0,&result);
	return result.a0==SMCCC_RET_SUCCESS?0:ENOTSUP;
}

int scmi_xfer(scmi_smc_data*data,uint8_t protocol,uint8_t command,const void*tx,size_t tx_length,void*rx,size_t rx_capacity,size_t*rx_length){
	uint32_t header;
	uint32_t response_header;
	uint32_t length;
	size_t available;
	size_t copy;
	int32_t status;
	int r;
	if(rx_length)*rx_length=0;
	if(unlikely(!data||tx_length>SCMI_MAX_PAYLOAD||(tx_length&&!tx)||(rx_capacity&&!rx)))return EINVAL;
	if(data->transport_type==SCMI_TRANSPORT_VIRTIO)
		return scmi_virtio_xfer(data,protocol,command,tx,tx_length,rx,rx_capacity,rx_length);
	if(unlikely(!data->shmem))return EINVAL;
	if(unlikely(SCMI_SHMEM_PAYLOAD+MAX(tx_length,(size_t)4)>data->shmem_size))return EMSGSIZE;
	mutex_lock_uninterruptible(&data->lock);
	if((r=scmi_wait_channel(data))!=0)goto out;
	data->token=(uint16_t)((data->token+1U)&0x3ffU);
	header=(uint32_t)command|((uint32_t)protocol<<10)|((uint32_t)data->token<<18);
	scmi_shmem_write32(data,SCMI_SHMEM_STATUS,0);
	scmi_shmem_write32(data,SCMI_SHMEM_FLAGS,0);
	scmi_shmem_write32(data,SCMI_SHMEM_LENGTH,(uint32_t)(4U+tx_length));
	scmi_shmem_write32(data,SCMI_SHMEM_HEADER,header);
	if(tx_length)scmi_shmem_write(data,SCMI_SHMEM_PAYLOAD,tx,tx_length);
	mem_barrier();
	if((r=scmi_signal_channel(data))!=0)goto out;
	if((r=scmi_wait_channel(data))!=0)goto out;
	response_header=scmi_shmem_read32(data,SCMI_SHMEM_HEADER);
	if((response_header&0x0fffffffU)!=(header&0x0fffffffU)){
		r=EPROTO;
		goto out;
	}
	length=scmi_shmem_read32(data,SCMI_SHMEM_LENGTH);
	if(length<8U||length>data->shmem_size-SCMI_SHMEM_HEADER){
		r=EPROTO;
		goto out;
	}
	status=(int32_t)scmi_shmem_read32(data,SCMI_SHMEM_PAYLOAD);
	if((r=scmi_status_to_errno(status))!=0)goto out;
	available=length-8U;
	if(rx_length)*rx_length=available;
	copy=MIN(available,rx_capacity);
	if(copy)scmi_shmem_read(data,SCMI_SHMEM_PAYLOAD+4U,rx,copy);
	r=available>rx_capacity?EMSGSIZE:0;
out:
	mutex_unlock(&data->lock);
	return r;
}

int scmi_protocol_version(scmi_smc_data*data,uint8_t protocol,uint32_t*version){
	uint8_t response[4];
	size_t length;
	int r=scmi_xfer(data,protocol,0,NULL,0,response,sizeof(response),&length);
	if(r)return r;
	if(length<sizeof(response))return EPROTO;
	if(version)*version=scmi_get_le32(response);
	return 0;
}

static void scmi_mailbox_receive(mbox_client*client,const void*message,size_t length){
	scmi_smc_data*data=client?client->con_priv:NULL;
	mbox_chan*ack;
	uint32_t flags;
	uint32_t doorbell=0;
	int r;
	(void)message;
	(void)length;
	if(unlikely(!data||data->rx_index==SCMI_MBOX_INVALID||client!=&data->mailbox_clients[data->rx_index]||!data->rx_shmem))return;
	flags=scmi_shmem_read32_region(data->rx_shmem,data->rx_io_width,SCMI_SHMEM_FLAGS);
	mem_barrier();
	scmi_shmem_write32_region(data->rx_shmem,data->rx_io_width,SCMI_SHMEM_STATUS,SCMI_SHMEM_CHANNEL_FREE);
	mem_barrier();
	if(!(flags&SCMI_SHMEM_INTR_ENABLED))return;
	ack=data->mailbox_chans[data->rx_reply_index!=SCMI_MBOX_INVALID?data->rx_reply_index:data->rx_index];
	if(!ack)return;
	r=mbox_send_message(ack,&doorbell,sizeof(doorbell));
	if(r<0)dev_warn(data->dev,"failed to acknowledge SCMI RX channel: %s",strerror(-r));
}

int scmi_setup_mailbox(scmi_smc_data*data){
	static const char*const names[]={"tx","tx_reply","rx","rx_reply"};
	const char*expected[SCMI_MAX_MAILBOXES]={NULL};
	int mailbox_count;
	int shmem_count;
	int name_count;
	int r;
	if(unlikely(!data||!data->dev))return EINVAL;
	mailbox_count=of_count_phandle_with_args(&data->dev->of,"mboxes","#mbox-cells");
	shmem_count=of_count_u32(&data->dev->of,"shmem");
	if(mailbox_count<=0||mailbox_count>4||shmem_count<=0||shmem_count>2||(mailbox_count==1&&shmem_count!=1)||(mailbox_count>=3&&shmem_count!=2))return EINVAL;
	data->mailbox_count=(unsigned)mailbox_count;
	data->shmem_count=(unsigned)shmem_count;
	data->tx_reply_index=SCMI_MBOX_INVALID;
	data->rx_index=SCMI_MBOX_INVALID;
	data->rx_reply_index=SCMI_MBOX_INVALID;
	expected[0]=names[0];
	switch(mailbox_count){
		case 1:
			break;
		case 2:
			if(shmem_count==2){
				data->rx_index=1;
				expected[1]=names[2];
			}else{
				data->tx_reply_index=1;
				expected[1]=names[1];
			}
			break;
		case 3:
			data->tx_reply_index=1;
			data->rx_index=2;
			expected[1]=names[1];
			expected[2]=names[2];
			break;
		case 4:
			data->tx_reply_index=1;
			data->rx_index=2;
			data->rx_reply_index=3;
			expected[1]=names[1];
			expected[2]=names[2];
			expected[3]=names[3];
			break;
		default:
			return EINVAL;
	}
	name_count=of_count_string(&data->dev->of,"mbox-names");
	if(name_count>0&&name_count!=mailbox_count)return EINVAL;
	for(int i=0;i<mailbox_count;i++)if(name_count>0){
		char*name=of_read_string_index(&data->dev->of,"mbox-names",i,NULL);
		bool matches=name&&strcmp(name,expected[i])==0;
		free(name);
		if(!matches)return EINVAL;
	}
	if(shmem_count==2&&(r=scmi_map_rx_shmem(data))!=0)return r;
	for(int i=0;i<mailbox_count;i++){
		mbox_client*client=&data->mailbox_clients[i];
		*client=(mbox_client){
			.dev=data->dev,
			.name=expected[i],
			.tx_tout_ms=SCMI_TIMEOUT_MS,
			.rx_tout_ms=SCMI_TIMEOUT_MS,
			.rx_callback=scmi_mailbox_receive,
			.con_priv=data,
		};
		if(name_count>0)data->mailbox_chans[i]=mbox_request_channel_by_name(data->dev,client,expected[i]);
		else data->mailbox_chans[i]=mbox_request_channel_by_index(data->dev,client,(unsigned)i);
		if(!data->mailbox_chans[i]){
			for(int j=i-1;j>=0;j--){
				mbox_free_channel(data->mailbox_chans[j]);
				data->mailbox_chans[j]=NULL;
			}
			return EPROBE_DEFER;
		}
	}
	return 0;
}

void scmi_release_transport(scmi_smc_data*data){
	if(!data)return;
	for(unsigned i=data->mailbox_count;i>0;i--){
		if(data->mailbox_chans[i-1U])mbox_free_channel(data->mailbox_chans[i-1U]);
		data->mailbox_chans[i-1U]=NULL;
	}
	data->mailbox_count=0;
	data->shmem_count=0;
	data->tx_reply_index=SCMI_MBOX_INVALID;
	data->rx_index=SCMI_MBOX_INVALID;
	data->rx_reply_index=SCMI_MBOX_INVALID;
	memzero(data->mailbox_clients,sizeof(data->mailbox_clients));
	scmi_unmap_shmem(data);
}
