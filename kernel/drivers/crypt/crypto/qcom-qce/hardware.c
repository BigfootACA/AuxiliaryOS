/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qce-driver.h"

uint32_t qce_read(const qce_device*qce,unsigned offset){
	return mmio_read32(qce->base+offset);
}

void qce_write(qce_device*qce,unsigned offset,uint32_t value){
	mmio_write32(qce->base+offset,value);
}

void qce_write_words(qce_device*qce,unsigned offset,const uint32_t*words,unsigned count){
	for(unsigned i=0;i<count;i++)qce_write(qce,offset+i*4U,words[i]);
}

void qce_clear_words(qce_device*qce,unsigned offset,unsigned count){
	for(unsigned i=0;i<count;i++)qce_write(qce,offset+i*4U,0);
}

unsigned qce_write_be_bytes(qce_device*qce,unsigned offset,const uint8_t*bytes,size_t length){
	unsigned words=(unsigned)((length+3U)/4U);
	for(unsigned i=0;i<words;i++){
		uint32_t value=0;
		for(unsigned j=0;j<4U;j++){
			size_t at=(size_t)i*4U+j;
			value=(value<<8)|(at<length?bytes[at]:0U);
		}
		qce_write(qce,offset+i*4U,value);
	}
	return words;
}

void qce_clear_keys(qce_device*qce){
	qce_clear_words(qce,QCE_REG_ENCR_KEY0,8);
	qce_clear_words(qce,QCE_REG_ENCR_XTS_KEY0,8);
	qce_clear_words(qce,QCE_REG_AUTH_KEY0,16);
	mem_barrier();
}

uint32_t qce_config(const qce_device*qce,bool little_endian){
	uint32_t beats=(QCE_BAM_BURST_SIZE/8U)-1U;
	uint32_t value=(beats<<QCE_CONFIG_REQ_SIZE_SHIFT)&QCE_CONFIG_REQ_SIZE_MASK;
	value|=((uint32_t)qce->pipe_pair<<QCE_CONFIG_PIPE_SHIFT)&QCE_CONFIG_PIPE_MASK;
	value|=QCE_CONFIG_MASK_DOUT_IRQ|QCE_CONFIG_MASK_DIN_IRQ|QCE_CONFIG_MASK_OP_DONE_IRQ|QCE_CONFIG_MASK_ERR_IRQ;
	if(little_endian)value|=QCE_CONFIG_LITTLE_ENDIAN;
	return value;
}

void qce_setup_common(qce_device*qce){
	qce_write(qce,QCE_REG_STATUS,0);
	qce_write(qce,QCE_REG_CONFIG,qce_config(qce,false));
	qce_clear_keys(qce);
}

void qce_go(qce_device*qce,bool result_dump){
	mem_barrier();
	qce_write(qce,QCE_REG_GOPROC,QCE_GOPROC_GO|(result_dump?QCE_GOPROC_RESULTS_DUMP:0));
}

static int qce_hardware_status(qce_device*qce){
	uint32_t status=qce_read(qce,QCE_REG_STATUS);
	uint32_t status2=qce_read(qce,QCE_REG_STATUS2);
	if((status&QCE_STATUS_ERRORS)||(status2&QCE_STATUS2_AXI_EXTRA)||!(status&QCE_STATUS_OPERATION_DONE)){
		dev_error(qce->dev,"operation failed, status %#x/%#x",status,status2);
		return ENXIO;
	}
	if(status&QCE_STATUS_MAC_FAILED)return EBADMSG;
	return 0;
}

int qce_stage_allocate(qce_device*qce,qce_stage*stage,size_t input_size,size_t output_size,size_t aux_size){
	size_t output_offset,aux_offset,total;
	if(!input_size||!aux_size)return EINVAL;
	if(input_size>SIZE_MAX-(QCE_BAM_BURST_SIZE-1U))return EOVERFLOW;
	output_offset=round_up(input_size,QCE_BAM_BURST_SIZE);
	if(output_size>SIZE_MAX-output_offset||output_offset+output_size>SIZE_MAX-(QCE_BAM_BURST_SIZE-1U))return EOVERFLOW;
	aux_offset=round_up(output_offset+output_size,QCE_BAM_BURST_SIZE);
	if(aux_size>SIZE_MAX-aux_offset)return EOVERFLOW;
	total=aux_offset+aux_size;
	memzero(stage,sizeof(*stage));
	stage->cpu=dma_alloc_coherent(qce->dev,total,&stage->dma);
	if(!stage->cpu)return ENOMEM;
	if(stage->dma>UINT32_MAX||total-1U>UINT32_MAX-stage->dma){
		dma_free_coherent(qce->dev,total,stage->cpu,stage->dma);
		memzero(stage,sizeof(*stage));
		return EOVERFLOW;
	}
	stage->size=total;
	stage->input=stage->cpu;
	stage->output=(uint8_t*)stage->cpu+output_offset;
	stage->aux=(uint8_t*)stage->cpu+aux_offset;
	stage->input_dma=stage->dma;
	stage->output_dma=stage->dma+output_offset;
	stage->aux_dma=stage->dma+aux_offset;
	memzero(stage->cpu,total);
	return 0;
}

void qce_stage_free(qce_device*qce,qce_stage*stage){
	if(!stage->cpu)return;
	memzero(stage->cpu,stage->size);
	dma_free_coherent(qce->dev,stage->size,stage->cpu,stage->dma);
	memzero(stage,sizeof(*stage));
}

static void qce_dma_complete(void*arg){
	qce_dma_wait*wait=arg;
	if(wait)complete(&wait->done);
}

int qce_dma_start(qce_device*qce,qce_dma_wait*wait,const dma_sg*input,unsigned input_count,const dma_sg*output,unsigned output_count){
	dma_async_tx_descriptor*rx_desc,*tx_desc;
	completion_init(&wait->done,"qcom-qce-dma");
	wait->rx_cookie=DMA_COOKIE_INVALID;
	wait->tx_cookie=DMA_COOKIE_INVALID;
	rx_desc=dmaengine_prep_slave_sg(qce->rx_channel,input,input_count,DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT|DMA_CTRL_ACK);
	if(!rx_desc)return ENOMEM;
	wait->rx_cookie=dmaengine_submit(rx_desc);
	if(wait->rx_cookie==DMA_COOKIE_INVALID){
		(void)dmaengine_desc_free(rx_desc);
		return EIO;
	}
	tx_desc=dmaengine_prep_slave_sg(qce->tx_channel,output,output_count,DMA_DEV_TO_MEM,DMA_PREP_INTERRUPT|DMA_CTRL_ACK);
	if(!tx_desc){
		(void)dmaengine_terminate_all(qce->rx_channel);
		return ENOMEM;
	}
	tx_desc->callback=qce_dma_complete;
	tx_desc->callback_param=wait;
	wait->tx_cookie=dmaengine_submit(tx_desc);
	if(wait->tx_cookie==DMA_COOKIE_INVALID){
		(void)dmaengine_desc_free(tx_desc);
		(void)dmaengine_terminate_all(qce->rx_channel);
		return EIO;
	}
	dma_async_issue_pending(qce->rx_channel);
	dma_async_issue_pending(qce->tx_channel);
	return 0;
}

static uint64_t qce_timeout_ms(size_t length){
	uint64_t megabytes=(uint64_t)(length/1048576U)+(length%1048576U!=0U);
	uint64_t timeout=QCE_TIMEOUT_MIN_MS+megabytes*1000U;
	return MIN(timeout,(uint64_t)QCE_TIMEOUT_MAX_MS);
}

int qce_dma_finish(qce_device*qce,qce_dma_wait*wait,size_t length){
	dma_status rx_status=DMA_TX_UNKNOWN,tx_status=DMA_TX_UNKNOWN;
	int r=wait_for_completion_timeout(&wait->done,qce_timeout_ms(length));
	rx_status=dmaengine_tx_status(qce->rx_channel,wait->rx_cookie,NULL);
	tx_status=dmaengine_tx_status(qce->tx_channel,wait->tx_cookie,NULL);
	if(!r){
		if(rx_status!=DMA_TX_COMPLETE||tx_status!=DMA_TX_COMPLETE)r=EIO;
	}else if(rx_status==DMA_TX_ERROR||tx_status==DMA_TX_ERROR)r=EIO;
	{
		int stop=dmaengine_terminate_all(qce->rx_channel);
		if(!r&&stop)r=stop;
		stop=dmaengine_terminate_all(qce->tx_channel);
		if(!r&&stop)r=stop;
	}
	if(!r)r=qce_hardware_status(qce);
	qce_clear_keys(qce);
	return r;
}

unsigned qce_algorithm_flags(crypto_algorithm algorithm){
	switch(algorithm){
		case CRYPTO_ALGORITHM_AES_ECB:return QCE_F_AES|QCE_F_ECB;
		case CRYPTO_ALGORITHM_AES_CBC:return QCE_F_AES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_AES_CTR:return QCE_F_AES|QCE_F_CTR;
		case CRYPTO_ALGORITHM_AES_XTS:return QCE_F_AES|QCE_F_XTS;
		case CRYPTO_ALGORITHM_DES_ECB:return QCE_F_DES|QCE_F_ECB;
		case CRYPTO_ALGORITHM_DES_CBC:return QCE_F_DES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_3DES_ECB:return QCE_F_3DES|QCE_F_ECB;
		case CRYPTO_ALGORITHM_3DES_CBC:return QCE_F_3DES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_SHA1:return QCE_F_SHA1;
		case CRYPTO_ALGORITHM_SHA256:return QCE_F_SHA256;
		case CRYPTO_ALGORITHM_HMAC_SHA1:return QCE_F_SHA1|QCE_F_HMAC;
		case CRYPTO_ALGORITHM_HMAC_SHA256:return QCE_F_SHA256|QCE_F_HMAC;
		case CRYPTO_ALGORITHM_AUTHENC_SHA1_DES_CBC:return QCE_F_SHA1|QCE_F_HMAC|QCE_F_DES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_AUTHENC_SHA1_3DES_CBC:return QCE_F_SHA1|QCE_F_HMAC|QCE_F_3DES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_AUTHENC_SHA256_DES_CBC:return QCE_F_SHA256|QCE_F_HMAC|QCE_F_DES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_AUTHENC_SHA256_3DES_CBC:return QCE_F_SHA256|QCE_F_HMAC|QCE_F_3DES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_AUTHENC_SHA256_AES_CBC:return QCE_F_SHA256|QCE_F_HMAC|QCE_F_AES|QCE_F_CBC;
		case CRYPTO_ALGORITHM_AES_CCM:return QCE_F_AES|QCE_F_CCM;
		case CRYPTO_ALGORITHM_AES_CCM_RFC4309:return QCE_F_AES|QCE_F_CCM|QCE_F_RFC4309;
		case CRYPTO_ALGORITHM_AES_CMAC:return QCE_F_CMAC;
		default:return 0;
	}
}

bool qce_supports(crypto_provider*provider,crypto_algorithm algorithm){
	qce_device*qce=provider?provider->private:NULL;
	unsigned flags=qce_algorithm_flags(algorithm);
	if(!qce||!flags)return false;
	if((flags&QCE_F_AES)&&!(qce->engines&QCE_ENGINE_AES))return false;
	if((flags&(QCE_F_DES|QCE_F_3DES))&&!(qce->engines&QCE_ENGINE_DES))return false;
	if((flags&(QCE_F_SHA1|QCE_F_SHA256))&&!(qce->engines&QCE_ENGINE_SHA))return false;
	if((flags&QCE_F_CCM)&&!(qce->engines&QCE_ENGINE_AUTH_AES))return false;
	if((flags&QCE_F_CMAC)&&!(qce->engines&QCE_ENGINE_AUTH_AES))return false;
	return true;
}

uint32_t qce_encryption_config(unsigned flags,size_t key_length,bool encrypt){
	uint32_t config=0;
	if(flags&QCE_F_AES){
		config|=QCE_ENCR_ALG_AES<<QCE_ENCR_ALG_SHIFT;
		config|=(key_length==32U?QCE_ENCR_KEY_AES256:QCE_ENCR_KEY_AES128)<<QCE_ENCR_KEY_SIZE_SHIFT;
	}else{
		config|=QCE_ENCR_ALG_DES<<QCE_ENCR_ALG_SHIFT;
		config|=((flags&QCE_F_3DES)?QCE_ENCR_KEY_3DES:QCE_ENCR_KEY_DES)<<QCE_ENCR_KEY_SIZE_SHIFT;
	}
	if(flags&QCE_F_ECB)config|=QCE_ENCR_MODE_ECB<<QCE_ENCR_MODE_SHIFT;
	else if(flags&QCE_F_CBC)config|=QCE_ENCR_MODE_CBC<<QCE_ENCR_MODE_SHIFT;
	else if(flags&QCE_F_CTR)config|=QCE_ENCR_MODE_CTR<<QCE_ENCR_MODE_SHIFT;
	else if(flags&QCE_F_XTS)config|=QCE_ENCR_MODE_XTS<<QCE_ENCR_MODE_SHIFT;
	else if(flags&QCE_F_CCM)config|=(QCE_ENCR_MODE_CCM<<QCE_ENCR_MODE_SHIFT)|QCE_ENCR_LAST_CCM;
	if(encrypt)config|=QCE_ENCR_ENCODE;
	return config;
}

uint32_t qce_auth_config(unsigned flags,size_t key_length,size_t tag_length,bool encrypt){
	uint32_t config=QCE_AUTH_FIRST|QCE_AUTH_LAST;
	if(flags&QCE_F_CCM){
		config|=QCE_AUTH_ALG_AES<<QCE_AUTH_ALG_SHIFT;
		config|=(key_length==32U?QCE_AUTH_KEY_AES256:QCE_AUTH_KEY_AES128)<<QCE_AUTH_KEY_SIZE_SHIFT;
		config|=QCE_AUTH_MODE_CCM<<QCE_AUTH_MODE_SHIFT;
		config|=((uint32_t)tag_length-1U)<<QCE_AUTH_SIZE_SHIFT;
		config|=4U<<QCE_AUTH_NONCE_WORDS_SHIFT;
		config|=(encrypt?QCE_AUTH_POS_BEFORE:QCE_AUTH_POS_AFTER)<<QCE_AUTH_POS_SHIFT;
	}else{
		config|=QCE_AUTH_ALG_SHA<<QCE_AUTH_ALG_SHIFT;
		config|=QCE_AUTH_MODE_HMAC<<QCE_AUTH_MODE_SHIFT;
		config|=((flags&QCE_F_SHA256)?QCE_AUTH_SIZE_SHA256:QCE_AUTH_SIZE_SHA1)<<QCE_AUTH_SIZE_SHIFT;
		config|=(encrypt?QCE_AUTH_POS_AFTER:QCE_AUTH_POS_BEFORE)<<QCE_AUTH_POS_SHIFT;
	}
	return config;
}
