/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qce-driver.h"

int qce_validate_cipher_hardware(unsigned flags,const crypto_request*r){
	size_t key_length=(flags&QCE_F_XTS)?r->key_length/2U:r->key_length;
	if((flags&QCE_F_AES)&&key_length==24U)return ENOTSUP;
	if((flags&QCE_F_XTS)&&!memcmp(r->key,r->key+r->key_length/2U,r->key_length/2U))return ENOKEY;
	if((flags&QCE_F_3DES)&&(!memcmp(r->key,r->key+8U,8U)||!memcmp(r->key+8U,r->key+16U,8U)||!memcmp(r->key,r->key+16U,8U)))return ENOKEY;
	if((flags&QCE_F_XTS)&&(r->length>QCE_XTS_DATA_UNIT_MAX||(r->length>512U&&r->length%512U)))return ENOTSUP;
	if(r->length>QCE_MAX_SEGMENT_SIZE)return E2BIG;
	return 0;
}

static void qce_setup_cipher(qce_device*qce,const crypto_request*r,unsigned flags){
	uint8_t swapped_iv[16];
	size_t key_length=(flags&QCE_F_XTS)?r->key_length/2U:r->key_length;
	qce_setup_common(qce);
	qce_write(qce,QCE_REG_AUTH_SEG_CFG,0);
	qce_write_be_bytes(qce,QCE_REG_ENCR_KEY0,r->key,key_length);
	if(flags&QCE_F_XTS){
		qce_write_be_bytes(qce,QCE_REG_ENCR_XTS_KEY0,r->key+key_length,key_length);
		qce_write(qce,QCE_REG_ENCR_XTS_DU_SIZE,(uint32_t)r->length);
	}
	if(!(flags&QCE_F_ECB)){
		if(flags&QCE_F_XTS){
			for(unsigned i=0;i<16U;i++)swapped_iv[i]=r->iv[15U-i];
			qce_write_be_bytes(qce,QCE_REG_CNTR0_IV0,swapped_iv,16U);
			memzero(swapped_iv,sizeof(swapped_iv));
		}else qce_write_be_bytes(qce,QCE_REG_CNTR0_IV0,r->iv,r->iv_length);
	}
	qce_write(qce,QCE_REG_ENCR_SEG_CFG,qce_encryption_config(flags,key_length,r->encrypt));
	qce_write(qce,QCE_REG_ENCR_SEG_SIZE,(uint32_t)r->length);
	qce_write(qce,QCE_REG_ENCR_SEG_START,0);
	if(flags&QCE_F_CTR){
		qce_write(qce,QCE_REG_CNTR_MASK,UINT32_MAX);
		qce_write(qce,QCE_REG_CNTR_MASK0,UINT32_MAX);
		qce_write(qce,QCE_REG_CNTR_MASK1,UINT32_MAX);
		qce_write(qce,QCE_REG_CNTR_MASK2,UINT32_MAX);
	}
	qce_write(qce,QCE_REG_SEG_SIZE,(uint32_t)r->length);
	qce_write(qce,QCE_REG_CONFIG,qce_config(qce,true));
	qce_go(qce,true);
}

int qce_submit_cipher(qce_device*qce,crypto_request*r,unsigned flags){
	qce_stage stage;
	qce_dma_wait wait;
	dma_sg input,output[2];
	int result;
	if(!r->length)return 0;
	if((result=qce_validate_cipher_hardware(flags,r))!=0)return result;
	if((result=qce_stage_allocate(qce,&stage,r->length,r->length,QCE_RESULT_SIZE))!=0)return result;
	memcpy(stage.input,r->src,r->length);
	input=(dma_sg){.addr=stage.input_dma,.len=r->length};
	output[0]=(dma_sg){.addr=stage.output_dma,.len=r->length};
	output[1]=(dma_sg){.addr=stage.aux_dma,.len=QCE_RESULT_SIZE};
	if((result=qce_dma_start(qce,&wait,&input,1,output,2))==0){
		qce_setup_cipher(qce,r,flags);
		result=qce_dma_finish(qce,&wait,r->length);
	}
	if(!result){
		memcpy(r->dst,stage.output,r->length);
		if(r->iv&&!(flags&QCE_F_ECB))memcpy(r->iv,((qce_result_dump*)stage.aux)->encr_cntr_iv,r->iv_length);
	}
	qce_stage_free(qce,&stage);
	return result;
}
