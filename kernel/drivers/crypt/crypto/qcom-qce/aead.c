/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qce-driver.h"

static int qce_constant_compare(const uint8_t*a,const uint8_t*b,size_t length){
	uint8_t different=0;
	for(size_t i=0;i<length;i++)different|=a[i]^b[i];
	return different?EBADMSG:0;
}

static void qce_setup_authenc(qce_device*qce,const crypto_request*r,unsigned flags,const uint8_t*auth_key,size_t auth_key_length){
	size_t digest_size=(flags&QCE_F_SHA256)?CRYPTO_SHA256_DIGEST_SIZE:CRYPTO_SHA1_DIGEST_SIZE;
	const uint32_t*initial=(flags&QCE_F_SHA256)?qce_sha256_initial:qce_sha1_initial;
	unsigned initial_words=(flags&QCE_F_SHA256)?8U:5U;
	qce_setup_common(qce);
	qce_clear_words(qce,QCE_REG_AUTH_IV0,16);
	qce_clear_words(qce,QCE_REG_AUTH_BYTECNT0,4);
	qce_write_words(qce,QCE_REG_AUTH_IV0,initial,initial_words);
	qce_write_be_bytes(qce,QCE_REG_AUTH_KEY0,auth_key,auth_key_length);
	qce_write_be_bytes(qce,QCE_REG_ENCR_KEY0,r->key,r->key_length);
	qce_write_be_bytes(qce,QCE_REG_CNTR0_IV0,r->iv,r->iv_length);
	qce_write(qce,QCE_REG_ENCR_SEG_CFG,qce_encryption_config(flags,r->key_length,r->encrypt));
	qce_write(qce,QCE_REG_AUTH_SEG_CFG,qce_auth_config(flags,auth_key_length,digest_size,r->encrypt));
	qce_write(qce,QCE_REG_ENCR_SEG_SIZE,(uint32_t)r->length);
	qce_write(qce,QCE_REG_ENCR_SEG_START,(uint32_t)r->associated_data_length);
	qce_write(qce,QCE_REG_AUTH_SEG_SIZE,(uint32_t)(r->associated_data_length+r->length));
	qce_write(qce,QCE_REG_AUTH_SEG_START,0);
	qce_write(qce,QCE_REG_SEG_SIZE,(uint32_t)(r->associated_data_length+r->length));
	qce_write(qce,QCE_REG_CONFIG,qce_config(qce,true));
	qce_go(qce,true);
}

int qce_submit_authenc(qce_device*qce,crypto_request*r,unsigned flags){
	uint8_t auth_key[QCE_SHA_BLOCK_SIZE];
	qce_stage stage;
	qce_dma_wait wait;
	dma_sg input,output[2];
	size_t total=r->associated_data_length+r->length;
	int result;
	if((result=qce_validate_cipher_hardware(flags,r))!=0)return result;
	if(r->associated_data_length>QCE_MAX_ASSOC_OFFSET||total>QCE_MAX_SEGMENT_SIZE)return E2BIG;
	if(!r->length)return ENOTSUP;
	qce_normalize_hmac_key(!!(flags&QCE_F_SHA256),r->auth_key,r->auth_key_length,auth_key);
	if((result=qce_stage_allocate(qce,&stage,total,total,QCE_RESULT_SIZE))!=0)goto out;
	if(r->associated_data_length)memcpy(stage.input,r->associated_data,r->associated_data_length);
	memcpy(stage.input+r->associated_data_length,r->src,r->length);
	input=(dma_sg){.addr=stage.input_dma,.len=total};
	output[0]=(dma_sg){.addr=stage.output_dma,.len=total};
	output[1]=(dma_sg){.addr=stage.aux_dma,.len=QCE_RESULT_SIZE};
	if((result=qce_dma_start(qce,&wait,&input,1,output,2))==0){
		qce_setup_authenc(qce,r,flags,auth_key,sizeof(auth_key));
		result=qce_dma_finish(qce,&wait,total);
	}
	if(!result&&!r->encrypt)result=qce_constant_compare((uint8_t*)((qce_result_dump*)stage.aux)->auth_iv,r->tag,r->tag_length);
	if(!result){
		memcpy(r->dst,stage.output+r->associated_data_length,r->length);
		if(r->encrypt)memcpy(r->tag,((qce_result_dump*)stage.aux)->auth_iv,r->tag_length);
	}
	qce_stage_free(qce,&stage);
out:
	memzero(auth_key,sizeof(auth_key));
	return result;
}

static int qce_ccm_format_aad(const crypto_request*r,uint8_t*destination,size_t*formatted_length){
	size_t header;
	if(!r->associated_data_length){
		*formatted_length=0;
		return 0;
	}
	if(r->associated_data_length>UINT32_MAX)return E2BIG;
	if(r->associated_data_length<0xff00U){
		header=2U;
		destination[0]=(uint8_t)(r->associated_data_length>>8);
		destination[1]=(uint8_t)r->associated_data_length;
	}else{
		header=QCE_CCM_AAD_HEADER_MAX;
		destination[0]=0xffU;
		destination[1]=0xfeU;
		qce_store_be32(destination+2U,(uint32_t)r->associated_data_length);
	}
	memcpy(destination+header,r->associated_data,r->associated_data_length);
	*formatted_length=round_up(r->associated_data_length+header,16U);
	return 0;
}

static int qce_ccm_iv(const crypto_request*r,unsigned flags,size_t message_length,uint8_t counter_iv[16],uint8_t nonce[16],size_t*key_length){
	unsigned length_bytes;
	memzero(counter_iv,16);
	memzero(nonce,16);
	if(flags&QCE_F_RFC4309){
		if(r->associated_data_length!=8U&&r->associated_data_length!=12U)return EINVAL;
		*key_length=r->key_length-QCE_CCM_RFC4309_SALT_SIZE;
		counter_iv[0]=3U;
		memcpy(counter_iv+1U,r->key+*key_length,QCE_CCM_RFC4309_SALT_SIZE);
		memcpy(counter_iv+4U,r->iv,8U);
	}else{
		*key_length=r->key_length;
		memcpy(counter_iv,r->iv,16U);
	}
	if(*key_length==24U)return ENOTSUP;
	length_bytes=(unsigned)counter_iv[0]+1U;
	if(length_bytes<2U||length_bytes>8U)return EINVAL;
	for(unsigned i=0;i<length_bytes;i++)counter_iv[15U-i]=0;
	if(length_bytes<sizeof(size_t)&&message_length>(((size_t)1U<<(length_bytes*8U))-1U))return E2BIG;
	memcpy(nonce,counter_iv,16U);
	if(r->associated_data_length)nonce[0]|=BIT(6);
	nonce[0]|=(uint8_t)(((r->tag_length-2U)/2U)<<3U);
	for(unsigned i=0;i<length_bytes;i++){
		nonce[15U-i]=(uint8_t)message_length;
		message_length>>=8;
	}
	return 0;
}

static void qce_setup_ccm(
	qce_device*qce,const crypto_request*r,unsigned flags,
	const uint8_t counter_iv[16],const uint8_t nonce[16],
	size_t key_length,size_t assoc_length
){
	uint32_t counter_words[4];
	qce_setup_common(qce);
	qce_write_be_bytes(qce,QCE_REG_ENCR_KEY0,r->key,key_length);
	qce_write_be_bytes(qce,QCE_REG_AUTH_KEY0,r->key,key_length);
	for(unsigned i=0;i<4U;i++)counter_words[i]=qce_load_be32(counter_iv+i*4U);
	qce_write_words(qce,QCE_REG_CNTR0_IV0,counter_words,4U);
	qce_write(qce,QCE_REG_CNTR0_IV0+12U,counter_words[3]+1U);
	qce_write_words(qce,QCE_REG_ENCR_CCM_INT_CNTR0,counter_words,4U);
	qce_write_be_bytes(qce,QCE_REG_AUTH_INFO_NONCE0,nonce,16U);
	qce_clear_words(qce,QCE_REG_AUTH_IV0,16);
	qce_clear_words(qce,QCE_REG_AUTH_BYTECNT0,4);
	qce_write(qce,QCE_REG_CNTR_MASK,UINT32_MAX);
	qce_write(qce,QCE_REG_CNTR_MASK0,UINT32_MAX);
	qce_write(qce,QCE_REG_CNTR_MASK1,UINT32_MAX);
	qce_write(qce,QCE_REG_CNTR_MASK2,UINT32_MAX);
	qce_write(qce,QCE_REG_ENCR_SEG_CFG,qce_encryption_config(flags,key_length,r->encrypt));
	qce_write(qce,QCE_REG_AUTH_SEG_CFG,qce_auth_config(flags,key_length,r->tag_length,r->encrypt));
	qce_write(qce,QCE_REG_ENCR_SEG_SIZE,(uint32_t)(r->length+(r->encrypt?0U:r->tag_length)));
	qce_write(qce,QCE_REG_ENCR_SEG_START,(uint32_t)assoc_length);
	qce_write(qce,QCE_REG_AUTH_SEG_SIZE,(uint32_t)(assoc_length+r->length));
	qce_write(qce,QCE_REG_AUTH_SEG_START,0);
	qce_write(qce,QCE_REG_SEG_SIZE,(uint32_t)(assoc_length+r->length+(r->encrypt?0U:r->tag_length)));
	qce_write(qce,QCE_REG_CONFIG,qce_config(qce,true));
	qce_go(qce,false);
	memzero(counter_words,sizeof(counter_words));
}

int qce_submit_ccm(qce_device*qce,crypto_request*r,unsigned flags){
	uint8_t counter_iv[16],nonce[16];
	qce_stage stage;
	qce_dma_wait wait;
	dma_sg input,output[2];
	size_t header=r->associated_data_length?(r->associated_data_length<0xff00U?2U:6U):0U;
	size_t assoc_length,input_size,output_size,key_length=0;
	int result;
	if(r->associated_data_length>UINT32_MAX||r->associated_data_length>SIZE_MAX-header||r->associated_data_length+header>SIZE_MAX-15U)return E2BIG;
	assoc_length=r->associated_data_length?round_up(r->associated_data_length+header,16U):0U;
	if(assoc_length>QCE_MAX_ASSOC_OFFSET||r->length>UINT32_MAX||assoc_length>UINT32_MAX-r->length)return E2BIG;
	if((result=qce_ccm_iv(r,flags,r->length,counter_iv,nonce,&key_length))!=0)goto out_keys;
	if(r->length>SIZE_MAX-assoc_length||(!r->encrypt&&r->tag_length>SIZE_MAX-assoc_length-r->length)){
		result=EOVERFLOW;
		goto out_keys;
	}
	input_size=assoc_length+r->length+(r->encrypt?0U:r->tag_length);
	output_size=assoc_length+r->length;
	if(!input_size){
		result=ENOTSUP;
		goto out_keys;
	}
	if((result=qce_stage_allocate(qce,&stage,input_size,output_size,QCE_CCM_RESULT_SIZE))!=0)goto out_keys;
	if((result=qce_ccm_format_aad(r,stage.input,&assoc_length))!=0)goto out_stage;
	if(r->length)memcpy(stage.input+assoc_length,r->src,r->length);
	if(!r->encrypt)memcpy(stage.input+assoc_length+r->length,r->tag,r->tag_length);
	input=(dma_sg){.addr=stage.input_dma,.len=input_size};
	output[0]=(dma_sg){.addr=stage.output_dma,.len=output_size};
	output[1]=(dma_sg){.addr=stage.aux_dma,.len=QCE_CCM_RESULT_SIZE};
	if((result=qce_dma_start(qce,&wait,&input,1,output_size?output:&output[1],output_size?2U:1U))==0){
		qce_setup_ccm(qce,r,flags,counter_iv,nonce,key_length,assoc_length);
		result=qce_dma_finish(qce,&wait,input_size);
	}
	if(!result){
		if(r->length)memcpy(r->dst,stage.output+assoc_length,r->length);
		if(r->encrypt)memcpy(r->tag,stage.aux,r->tag_length);
	}
out_stage:
	qce_stage_free(qce,&stage);
out_keys:
	memzero(counter_iv,sizeof(counter_iv));
	memzero(nonce,sizeof(nonce));
	return result;
}
