/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"

int adreno_hfi_command_reply(adreno_exec*exec,unsigned id,const uint32_t*message,unsigned words,
	uint32_t*reply,unsigned capacity,unsigned*reply_words){
	uint32_t sequence,response[32],request;
	uint64_t start;
	unsigned count,skipped=0;
	uint32_t last=0;
	int error;
	if(reply_words)*reply_words=0;
	if(!exec||!exec->config||!exec->config->info||(!reply&&capacity))return EINVAL;
	unsigned version=exec->config->info->hfi_version;
	if(version!=1U&&version!=2U)return ENOTSUP;
	if((error=adreno_hfi_queue_write(&exec->hfi.queues[0],id,message,words,&sequence))!=0)return error;
	request=(sequence<<20)|(words<<8)|id;
	if((error=adreno_write(exec,AD_GMU_INTR_SET,1U))!=0)return error;
	start=adreno_now(exec);
	do{
		error=adreno_hfi_queue_read(&exec->hfi.queues[1],response,ARRAY_SIZE(response),&count);
		if(error==EAGAIN){adreno_progress(exec);continue;}
		if(error)return error;
		if(count<3U||((response[0]>>16)&15U)!=(version==1U?2U:1U)){
			log_error("HFI command %u response count %u words %#x %#x %#x",id,count,
				count?response[0]:0U,count>1U?response[1]:0U,count>2U?response[2]:0U);
			return EPROTO;
		}
		if(((response[1]>>20)&0xfffU)!=sequence){
			last=response[1];
			skipped++;
			continue;
		}
			uint32_t mask=version==1U?0xfff000ffU:~(uint32_t)BIT(19);
		if((response[1]&mask)!=(request&mask)||(version==1U&&(response[0]&255U)!=126U)){
			log_debug("HFI command %u ACK %#x return %#x expected %#x status %#x",
				id,response[0],response[1],request,response[2]);
			return EPROTO;
		}
		if((error=adreno_write(exec,AD_GMU_INTR_CLR,1U))!=0)return error;
		if(response[2])log_error("HFI command %u failed: %#x",id,response[2]);
		if(response[2])return EIO;
		if(reply){
			if(count-3U>capacity)return EMSGSIZE;
			memcpy(reply,response+3U,(count-3U)*4U);
		}
		if(reply_words)*reply_words=count-3U;
		return 0;
	}while(adreno_now(exec)-start<1000U);
	/* Sample shared memory before the caller resets the GMU. */
	const volatile adreno_hfi_queue_header*tx=exec->hfi.queues[0].header;
	const volatile adreno_hfi_queue_header*rx=exec->hfi.queues[1].header;
	adreno_barrier();
	log_error("HFI timeout id=%u seq=%u request=%#x tx r/w=%u/%u rx r/w=%u/%u dropped=%u skipped=%u last=%#x",
		id,sequence,request,tx->read_index,tx->write_index,rx->read_index,
		rx->write_index,rx->dropped,skipped,last);
	return ETIMEDOUT;
}
int adreno_hfi_command(adreno_exec*exec,unsigned id,const uint32_t*message,unsigned words){
	return adreno_hfi_command_reply(exec,id,message,words,NULL,0,NULL);
}
