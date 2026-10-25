/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qce-driver.h"

void qce_normalize_hmac_key(bool sha256,const uint8_t*key,size_t key_length,uint8_t normalized[QCE_SHA_BLOCK_SIZE]){
	memzero(normalized,QCE_SHA_BLOCK_SIZE);
	if(key_length>QCE_SHA_BLOCK_SIZE)qce_software_hash(sha256,key,key_length,normalized);
	else memcpy(normalized,key,key_length);
}

static void qce_setup_hash(qce_device*qce,const crypto_request*r,unsigned flags,const uint8_t*hmac_key){
	const uint32_t*initial=(flags&QCE_F_SHA256)?qce_sha256_initial:qce_sha1_initial;
	unsigned initial_words=(flags&QCE_F_SHA256)?8U:5U;
	uint32_t auth_size=(flags&QCE_F_SHA256)?QCE_AUTH_SIZE_SHA256:QCE_AUTH_SIZE_SHA1;
	uint32_t auth=(QCE_AUTH_ALG_SHA<<QCE_AUTH_ALG_SHIFT)|(auth_size<<QCE_AUTH_SIZE_SHIFT)|QCE_AUTH_FIRST|QCE_AUTH_LAST;
	qce_setup_common(qce);
	qce_clear_words(qce,QCE_REG_AUTH_IV0,16);
	qce_clear_words(qce,QCE_REG_AUTH_BYTECNT0,4);
	if(flags&QCE_F_CMAC){
		auth=(QCE_AUTH_ALG_AES<<QCE_AUTH_ALG_SHIFT)|(QCE_AUTH_MODE_CMAC<<QCE_AUTH_MODE_SHIFT)|
			(QCE_AUTH_SIZE_16_BYTES<<QCE_AUTH_SIZE_SHIFT);
		if(r->key_length==32)auth|=QCE_AUTH_KEY_AES256<<QCE_AUTH_KEY_SIZE_SHIFT;
		qce_write_be_bytes(qce,QCE_REG_AUTH_KEY0,r->key,r->key_length);
	}else if(flags&QCE_F_HMAC){
		qce_write_words(qce,QCE_REG_AUTH_IV0,initial,initial_words);
		auth|=QCE_AUTH_MODE_HMAC<<QCE_AUTH_MODE_SHIFT;
		qce_write_be_bytes(qce,QCE_REG_AUTH_KEY0,hmac_key,QCE_SHA_BLOCK_SIZE);
	}else{
		qce_write_words(qce,QCE_REG_AUTH_IV0,initial,initial_words);
		auth|=QCE_AUTH_MODE_HASH<<QCE_AUTH_MODE_SHIFT;
	}
	qce_write(qce,QCE_REG_AUTH_SEG_CFG,auth);
	qce_write(qce,QCE_REG_AUTH_SEG_SIZE,(uint32_t)r->length);
	qce_write(qce,QCE_REG_AUTH_SEG_START,0);
	qce_write(qce,QCE_REG_ENCR_SEG_CFG,0);
	qce_write(qce,QCE_REG_ENCR_SEG_SIZE,0);
	qce_write(qce,QCE_REG_SEG_SIZE,(uint32_t)r->length);
	qce_write(qce,QCE_REG_CONFIG,qce_config(qce,true));
	qce_go(qce,true);
}

int qce_submit_hash(qce_device*qce,crypto_request*r,unsigned flags){
	uint8_t normalized[QCE_SHA_BLOCK_SIZE]={0};
	qce_stage stage;
	qce_dma_wait wait;
	dma_sg input,output;
	bool sha256=!!(flags&QCE_F_SHA256);
	int result;
	if(r->length>QCE_MAX_SEGMENT_SIZE)return E2BIG;
	if((flags&QCE_F_CMAC)&&(!r->length||r->key_length==24))return ENOTSUP;
	if(flags&QCE_F_HMAC){
		if(!r->length){
			qce_software_hmac(sha256,r->auth_key,r->auth_key_length,NULL,0,r->digest);
			return 0;
		}
		qce_normalize_hmac_key(sha256,r->auth_key,r->auth_key_length,normalized);
	}else if(!r->length){
		qce_software_hash(sha256,NULL,0,r->digest);
		return 0;
	}
	if((result=qce_stage_allocate(qce,&stage,r->length,0,QCE_RESULT_SIZE))!=0)goto out;
	memcpy(stage.input,r->src,r->length);
	input=(dma_sg){.addr=stage.input_dma,.len=r->length};
	output=(dma_sg){.addr=stage.aux_dma,.len=QCE_RESULT_SIZE};
	if((result=qce_dma_start(qce,&wait,&input,1,&output,1))==0){
		qce_setup_hash(qce,r,flags,normalized);
		result=qce_dma_finish(qce,&wait,r->length);
	}
	if(!result){
		size_t size=(flags&QCE_F_CMAC)?16:sha256?CRYPTO_SHA256_DIGEST_SIZE:CRYPTO_SHA1_DIGEST_SIZE;
		memcpy(r->digest,((qce_result_dump*)stage.aux)->auth_iv,size);
	}
	qce_stage_free(qce,&stage);
out:
	memzero(normalized,sizeof(normalized));
	return result;
}
