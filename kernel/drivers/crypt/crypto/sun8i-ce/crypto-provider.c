/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner Crypto Engine provider, based on Linux sun8i-ce.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/crypt/crypto.h>
#include<kernel/task/sync.h>
#include"sun8i-ce.h"

static uint32_t ce_hash_capability(crypto_algorithm algorithm){
	switch(algorithm){
		case CRYPTO_ALGORITHM_MD5:return CE_HASH_MD5;
		case CRYPTO_ALGORITHM_SHA1:return CE_HASH_SHA1;
		case CRYPTO_ALGORITHM_SHA224:return CE_HASH_SHA224;
		case CRYPTO_ALGORITHM_SHA256:return CE_HASH_SHA256;
		case CRYPTO_ALGORITHM_SHA384:return CE_HASH_SHA384;
		case CRYPTO_ALGORITHM_SHA512:return CE_HASH_SHA512;
		default:return 0;
	}
}

static uint32_t ce_hash_algorithm(crypto_algorithm algorithm){
	switch(algorithm){
		case CRYPTO_ALGORITHM_MD5:return CE_ALG_MD5;
		case CRYPTO_ALGORITHM_SHA1:return CE_ALG_SHA1;
		case CRYPTO_ALGORITHM_SHA224:return CE_ALG_SHA224;
		case CRYPTO_ALGORITHM_SHA256:return CE_ALG_SHA256;
		case CRYPTO_ALGORITHM_SHA384:return CE_ALG_SHA384;
		case CRYPTO_ALGORITHM_SHA512:return CE_ALG_SHA512;
		default:return CE_ALG_NONE;
	}
}

static bool ce_supports(crypto_provider*provider,crypto_algorithm algorithm){
	sun8i_ce*ce=provider?provider->private:NULL;
	uint32_t capability=ce_hash_capability(algorithm);
	if(!ce)return false;
	if(capability)return !!(ce->variant->hash_mask&capability);
	switch(algorithm){
		case CRYPTO_ALGORITHM_AES_ECB:
		case CRYPTO_ALGORITHM_AES_CBC:
		case CRYPTO_ALGORITHM_DES_ECB:
		case CRYPTO_ALGORITHM_DES_CBC:
		case CRYPTO_ALGORITHM_3DES_ECB:
		case CRYPTO_ALGORITHM_3DES_CBC:return true;
		default:return false;
	}
}

static int ce_hash_sizes(crypto_algorithm algorithm,size_t*block,size_t*digest,size_t*hardware_digest){
	if(unlikely(!block||!digest||!hardware_digest))return EINVAL;
	switch(algorithm){
		case CRYPTO_ALGORITHM_MD5:
			*block=CRYPTO_HASH_BLOCK_SIZE;
			*digest=*hardware_digest=CRYPTO_MD5_DIGEST_SIZE;
			break;
		case CRYPTO_ALGORITHM_SHA1:
			*block=CRYPTO_HASH_BLOCK_SIZE;
			*digest=*hardware_digest=CRYPTO_SHA1_DIGEST_SIZE;
			break;
		case CRYPTO_ALGORITHM_SHA224:
			*block=CRYPTO_HASH_BLOCK_SIZE;
			*digest=CRYPTO_SHA224_DIGEST_SIZE;
			*hardware_digest=CRYPTO_SHA256_DIGEST_SIZE;
			break;
		case CRYPTO_ALGORITHM_SHA256:
			*block=CRYPTO_HASH_BLOCK_SIZE;
			*digest=*hardware_digest=CRYPTO_SHA256_DIGEST_SIZE;
			break;
		case CRYPTO_ALGORITHM_SHA384:
			*block=CRYPTO_HASH_BLOCK_SIZE_128;
			*digest=CRYPTO_SHA384_DIGEST_SIZE;
			*hardware_digest=CRYPTO_SHA512_DIGEST_SIZE;
			break;
		case CRYPTO_ALGORITHM_SHA512:
			*block=CRYPTO_HASH_BLOCK_SIZE_128;
			*digest=*hardware_digest=CRYPTO_SHA512_DIGEST_SIZE;
			break;
		default:return ENOTSUP;
	}
	return 0;
}

static bool ce_hash_padded_length(size_t length,size_t block,size_t*padded){
	size_t length_bytes=block==CRYPTO_HASH_BLOCK_SIZE_128?16U:8U;
	if(length>SIZE_MAX-1U-length_bytes)return false;
	length+=1U+length_bytes;
	if(length>SIZE_MAX-(block-1U))return false;
	*padded=(length+block-1U)&~(block-1U);
	return true;
}

static bool ce_accepts(crypto_provider*provider,const crypto_request*request){
	sun8i_ce*ce=provider?provider->private:NULL;
	size_t padded,block,digest,hardware_digest;
	if(!ce||!request||!ce_supports(provider,request->algorithm))return false;
	if(ce_hash_capability(request->algorithm)){
		if(ce_hash_sizes(request->algorithm,&block,&digest,&hardware_digest)||!ce_hash_padded_length(request->length,block,&padded))return false;
		if(ce->variant->hash_length_bits)return padded<=UINT32_MAX/8U;
		return padded/4U<=UINT32_MAX;
	}
	return request->length<=UINT32_MAX;
}

static int ce_submit_cipher(sun8i_ce*ce,crypto_request*request){
	ce_dma_buffer task_buffer={0},source={0},destination={0},key={0},iv={0};
	ce_task*task;
	uint32_t algorithm,mode,key_size=0;
	size_t iv_size=request->iv?request->iv_length:0;
	int r;
	if(!request->length)return 0;
	switch(request->algorithm){
		case CRYPTO_ALGORITHM_AES_ECB:
		case CRYPTO_ALGORITHM_AES_CBC:
			algorithm=CE_ALG_AES;
			key_size=request->key_length==16?CE_AES_128BITS:request->key_length==24?CE_AES_192BITS:CE_AES_256BITS;
			break;
		case CRYPTO_ALGORITHM_DES_ECB:
		case CRYPTO_ALGORITHM_DES_CBC:algorithm=CE_ALG_DES;break;
		case CRYPTO_ALGORITHM_3DES_ECB:
		case CRYPTO_ALGORITHM_3DES_CBC:algorithm=CE_ALG_3DES;break;
		default:return ENOTSUP;
	}
	mode=request->algorithm==CRYPTO_ALGORITHM_AES_CBC||request->algorithm==CRYPTO_ALGORITHM_DES_CBC||
		request->algorithm==CRYPTO_ALGORITHM_3DES_CBC?CE_OP_CBC:CE_OP_ECB;
	if((r=sun8i_ce_dma_alloc(ce,&task_buffer,sizeof(ce_task)))!=0)goto out;
	if((r=sun8i_ce_dma_alloc(ce,&source,request->length))!=0)goto out;
	if((r=sun8i_ce_dma_alloc(ce,&destination,request->length))!=0)goto out;
	if((r=sun8i_ce_dma_alloc(ce,&key,request->key_length))!=0)goto out;
	if(iv_size&&(r=sun8i_ce_dma_alloc(ce,&iv,iv_size))!=0)goto out;
	memcpy(source.cpu,request->src,request->length);
	memcpy(key.cpu,request->key,request->key_length);
	if(iv_size)memcpy(iv.cpu,request->iv,iv_size);
	task=task_buffer.cpu;
	task->id=0;
	task->common=algorithm|CE_COMM_INT|(request->encrypt?0:CE_DECRYPTION);
	task->symmetric=mode|key_size;
	task->key=sun8i_ce_dma_address(ce,&key);
	if(iv_size)task->iv=sun8i_ce_dma_address(ce,&iv);
	if(ce->variant->cipher_length_bytes)task->data_length=(uint32_t)request->length;
	else task->data_length=(uint32_t)(request->length/4U);
	task->source[0]=(ce_sginfo){
		.addr=sun8i_ce_dma_address(ce,&source),
		.len=(uint32_t)(request->length/4U),
	};
	task->destination[0]=(ce_sginfo){
		.addr=sun8i_ce_dma_address(ce,&destination),
		.len=(uint32_t)(request->length/4U),
	};
	if((r=sun8i_ce_run_task(ce,0,&task_buffer))!=0)goto out;
	memcpy(request->dst,destination.cpu,request->length);
	if(iv_size){
		const uint8_t*last;
		if(request->encrypt)last=(const uint8_t*)destination.cpu+request->length-iv_size;
		else last=(const uint8_t*)source.cpu+request->length-iv_size;
		memcpy(request->iv,last,iv_size);
	}
out:
	sun8i_ce_dma_free(ce,&iv);
	sun8i_ce_dma_free(ce,&key);
	sun8i_ce_dma_free(ce,&destination);
	sun8i_ce_dma_free(ce,&source);
	sun8i_ce_dma_free(ce,&task_buffer);
	return r;
}

static int ce_submit_hash(sun8i_ce*ce,crypto_request*request){
	ce_dma_buffer task_buffer={0},source={0},destination={0};
	ce_task*task;
	uint8_t*bytes;
	uint32_t algorithm;
	size_t padded,block,digest_size,hardware_digest_size;
	uint64_t bits=(uint64_t)request->length*8U;
	int r;
	if((r=ce_hash_sizes(request->algorithm,&block,&digest_size,&hardware_digest_size))!=0)return r;
	algorithm=ce_hash_algorithm(request->algorithm);
	if(algorithm==CE_ALG_NONE)return ENOTSUP;
	if(!ce_hash_padded_length(request->length,block,&padded))return EOVERFLOW;
	if((r=sun8i_ce_dma_alloc(ce,&task_buffer,sizeof(ce_task)))!=0)goto out;
	if((r=sun8i_ce_dma_alloc(ce,&source,padded))!=0)goto out;
	if((r=sun8i_ce_dma_alloc(ce,&destination,hardware_digest_size))!=0)goto out;
	if(request->length)memcpy(source.cpu,request->src,request->length);
	bytes=source.cpu;
	bytes[request->length]=0x80U;
	if(request->algorithm==CRYPTO_ALGORITHM_MD5){
		for(unsigned i=0;i<8;i++)bytes[padded-8U+i]=(uint8_t)(bits>>(i*8U));
	}else if(block==CRYPTO_HASH_BLOCK_SIZE_128){
		uint64_t high=(uint64_t)request->length>>61;
		for(unsigned i=0;i<8;i++){
			bytes[padded-16U+i]=(uint8_t)(high>>(56U-i*8U));
			bytes[padded-8U+i]=(uint8_t)(bits>>(56U-i*8U));
		}
	}else for(unsigned i=0;i<8;i++)bytes[padded-1U-i]=(uint8_t)(bits>>(i*8U));
	task=task_buffer.cpu;
	task->id=0;
	task->common=algorithm|CE_COMM_INT;
	if(ce->variant->hash_length_bits)task->data_length=(uint32_t)(padded*8U);
	else task->data_length=(uint32_t)(padded/4U);
	task->source[0]=(ce_sginfo){
		.addr=sun8i_ce_dma_address(ce,&source),
		.len=(uint32_t)(padded/4U),
	};
	task->destination[0]=(ce_sginfo){
		.addr=sun8i_ce_dma_address(ce,&destination),
		.len=(uint32_t)(hardware_digest_size/4U),
	};
	if((r=sun8i_ce_run_task(ce,0,&task_buffer))==0)memcpy(request->digest,destination.cpu,digest_size);
out:
	sun8i_ce_dma_free(ce,&destination);
	sun8i_ce_dma_free(ce,&source);
	sun8i_ce_dma_free(ce,&task_buffer);
	return r;
}

static int ce_submit(crypto_provider*provider,crypto_request*request){
	sun8i_ce*ce=provider?provider->private:NULL;
	int r;
	if(unlikely(!ce||!request))return EINVAL;
	CHKRET(mutex_lock(&ce->hardware_lock));
	if(ce_hash_capability(request->algorithm))r=ce_submit_hash(ce,request);
	else r=ce_submit_cipher(ce,request);
	mutex_unlock(&ce->hardware_lock);
	return r;
}

const crypto_provider_ops sun8i_ce_crypto_ops={
	.supports=ce_supports,
	.accepts=ce_accepts,
	.submit=ce_submit,
};
