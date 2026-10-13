/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip RK3288/RK3328/RK3399 crypto accelerator, based on Linux mainline. */

#define TAG "rockchip-crypto"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/dma.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hwrng.h>
#include<platform.h>
#include "rockchip-crypto.h"

#define RK_CRYPTO_INTSTS              0x0000U
#define RK_CRYPTO_INTENA              0x0004U
#define RK_CRYPTO_CTRL                0x0008U
#define RK_CRYPTO_CONF                0x000cU
#define RK_CRYPTO_BRDMAS              0x0010U
#define RK_CRYPTO_BTDMAS              0x0014U
#define RK_CRYPTO_BRDMAL              0x0018U
#define RK_CRYPTO_HRDMAS              0x001cU
#define RK_CRYPTO_HRDMAL              0x0020U

#define RK_CRYPTO_HASH_DONE_INT       BIT(4)
#define RK_CRYPTO_HRDMA_ERR_INT       BIT(3)
#define RK_CRYPTO_HRDMA_DONE_INT      BIT(2)
#define RK_CRYPTO_BCDMA_ERR_INT       BIT(1)
#define RK_CRYPTO_BCDMA_DONE_INT      BIT(0)
#define RK_CRYPTO_ALL_INTERRUPTS      0x3fU

#define RK_CRYPTO_WRITE_MASK          (0xffffU<<16)
#define RK_CRYPTO_TRNG_START          BIT(8)
#define RK_CRYPTO_HASH_FLUSH          BIT(6)
#define RK_CRYPTO_HASH_START          BIT(3)
#define RK_CRYPTO_BLOCK_START         BIT(2)

#define RK_CRYPTO_BYTESWAP_HRFIFO     BIT(5)
#define RK_CRYPTO_BYTESWAP_BTFIFO     BIT(4)
#define RK_CRYPTO_BYTESWAP_BRFIFO     BIT(3)
#define RK_CRYPTO_DESSEL              BIT(2)

#define RK_CRYPTO_AES_CTRL            0x0080U
#define RK_CRYPTO_AES_BYTESWAP_KEY    BIT(10)
#define RK_CRYPTO_AES_BYTESWAP_IV     BIT(9)
#define RK_CRYPTO_AES_KEY_CHANGE      BIT(6)
#define RK_CRYPTO_AES_CBC_MODE        (1U<<4)
#define RK_CRYPTO_AES_192BIT_KEY      (1U<<2)
#define RK_CRYPTO_AES_256BIT_KEY      (2U<<2)
#define RK_CRYPTO_AES_FIFO_MODE       BIT(1)
#define RK_CRYPTO_AES_DEC             BIT(0)
#define RK_CRYPTO_AES_IV_0            0x00a8U
#define RK_CRYPTO_AES_KEY_0           0x00b8U

#define RK_CRYPTO_TDES_CTRL           0x0100U
#define RK_CRYPTO_TDES_BYTESWAP_KEY   BIT(8)
#define RK_CRYPTO_TDES_BYTESWAP_IV    BIT(7)
#define RK_CRYPTO_TDES_CHAINMODE_CBC  BIT(4)
#define RK_CRYPTO_TDES_SELECT         BIT(2)
#define RK_CRYPTO_TDES_FIFO_MODE      BIT(1)
#define RK_CRYPTO_TDES_DEC            BIT(0)
#define RK_CRYPTO_TDES_IV_0           0x0118U
#define RK_CRYPTO_TDES_KEY1_0         0x0120U

#define RK_CRYPTO_HASH_CTRL           0x0180U
#define RK_CRYPTO_HASH_STS            0x0184U
#define RK_CRYPTO_HASH_MSG_LEN        0x0188U
#define RK_CRYPTO_HASH_DOUT_0         0x018cU
#define RK_CRYPTO_HASH_SWAP_DO        BIT(3)
#define RK_CRYPTO_HASH_SHA1           0U
#define RK_CRYPTO_HASH_MD5            1U
#define RK_CRYPTO_HASH_SHA256         2U

#define RK_CRYPTO_TRNG_CTRL           0x0200U
#define RK_CRYPTO_OSC_ENABLE          BIT(16)
#define RK_CRYPTO_TRNG_DOUT_0         0x0204U
#define RK_CRYPTO_RNG_SAMPLE          1200U
#define RK_CRYPTO_MAX_TRNG_BYTES      32U

#define RK_CRYPTO_POLL_US             10U
#define RK_CRYPTO_DMA_TIMEOUT_US      2000000U
#define RK_CRYPTO_HASH_TIMEOUT_US     1000U
#define RK_CRYPTO_TRNG_TIMEOUT_US     2000U

typedef struct rk_crypto_stage{
	void*cpu;
	dma_addr_t dma;
	size_t size;
	uint8_t*input;
	uint8_t*output;
	dma_addr_t input_dma;
	dma_addr_t output_dma;
}rk_crypto_stage;

static inline uint32_t rk_read(rk_crypto*rk,unsigned offset){
	return mmio_read32(rk->base+offset);
}

static inline void rk_write(rk_crypto*rk,unsigned offset,uint32_t value){
	mmio_write32(rk->base+offset,value);
}

static void rk_write_bytes(rk_crypto*rk,unsigned offset,const uint8_t*data,size_t length){
	while(length){
		uint32_t value=0;
		size_t chunk=MIN(length,sizeof(value));
		memcpy(&value,data,chunk);
		rk_write(rk,offset,value);
		data+=chunk,length-=chunk,offset+=4U;
	}
}

static void rk_store_le32(uint8_t*out,uint32_t value){
	out[0]=(uint8_t)value,out[1]=(uint8_t)(value>>8);
	out[2]=(uint8_t)(value>>16),out[3]=(uint8_t)(value>>24);
}

static int rk_poll_mask(rk_crypto*rk,unsigned offset,uint32_t mask,uint32_t expected,unsigned timeout_us){
	for(unsigned elapsed=0;elapsed<timeout_us;elapsed+=RK_CRYPTO_POLL_US){
		if((rk_read(rk,offset)&mask)==expected)return 0;
		usleep(RK_CRYPTO_POLL_US);
	}
	return ETIMEDOUT;
}

static int rk_stage_allocate(rk_crypto*rk,rk_crypto_stage*stage,size_t length,bool output){
	size_t input_size,output_offset,total;
	if(!length||length>UINT32_MAX)return length?E2BIG:EINVAL;
	if(length>SIZE_MAX-3U)return EOVERFLOW;
	input_size=round_up(length,4U);
	if(input_size>SIZE_MAX-63U)return EOVERFLOW;
	output_offset=round_up(input_size,64U);
	if(output&&input_size>SIZE_MAX-output_offset)return EOVERFLOW;
	total=output?output_offset+input_size:input_size;
	memzero(stage,sizeof(*stage));
	stage->cpu=dma_alloc_coherent(rk->dev,total,&stage->dma);
	if(!stage->cpu)return ENOMEM;
	if(stage->dma>UINT32_MAX||total-1U>UINT32_MAX-stage->dma){
		dma_free_coherent(rk->dev,total,stage->cpu,stage->dma);
		memzero(stage,sizeof(*stage));
		return EOVERFLOW;
	}
	stage->size=total,stage->input=stage->cpu;
	stage->input_dma=stage->dma;
	if(output){
		stage->output=(uint8_t*)stage->cpu+output_offset;
		stage->output_dma=stage->dma+output_offset;
	}
	return 0;
}

static void rk_stage_free(rk_crypto*rk,rk_crypto_stage*stage){
	if(!stage||!stage->cpu)return;
	memzero(stage->cpu,stage->size);
	dma_free_coherent(rk->dev,stage->size,stage->cpu,stage->dma);
	memzero(stage,sizeof(*stage));
}

static bool rk_is_cipher(crypto_algorithm algorithm){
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

static bool rk_supports(crypto_provider*provider,crypto_algorithm algorithm){
	(void)provider;
	return rk_is_cipher(algorithm)||algorithm==CRYPTO_ALGORITHM_SHA1||
		algorithm==CRYPTO_ALGORITHM_SHA256||
		algorithm==CRYPTO_ALGORITHM_MD5;
}

static bool rk_accepts(crypto_provider*provider,const crypto_request*r){
	(void)provider;
	if(!r||!rk_supports(provider,r->algorithm)||r->length>UINT32_MAX)
		return false;
	if(
		(r->algorithm==CRYPTO_ALGORITHM_3DES_ECB||r->algorithm==CRYPTO_ALGORITHM_3DES_CBC)&&
		(!memcmp(r->key,r->key+8U,8U)||!memcmp(r->key+8U,r->key+16U,8U)||!memcmp(r->key,r->key+16U,8U))
	)return false;
	return true;
}

static int rk_wait_dma(rk_crypto*rk,uint32_t done,uint32_t error){
	uint32_t status;
	for(unsigned elapsed=0;elapsed<RK_CRYPTO_DMA_TIMEOUT_US;elapsed+=RK_CRYPTO_POLL_US){
		status=rk_read(rk,RK_CRYPTO_INTSTS);
		if(status&error){
			rk_write(rk,RK_CRYPTO_INTSTS,status);
			return EIO;
		}
		if(status&done){
			rk_write(rk,RK_CRYPTO_INTSTS,status);
			return 0;
		}
		usleep(RK_CRYPTO_POLL_US);
	}
	return ETIMEDOUT;
}

void rk_crypto_clear_cipher_state(rk_crypto*rk){
	for(unsigned offset=RK_CRYPTO_AES_IV_0;offset<=RK_CRYPTO_AES_KEY_0+28U;offset+=4U)rk_write(rk,offset,0);
	for(unsigned offset=RK_CRYPTO_TDES_IV_0;offset<=RK_CRYPTO_TDES_KEY1_0+20U;offset+=4U)rk_write(rk,offset,0);
}

static int rk_submit_cipher(rk_crypto*rk,crypto_request*r){
	rk_crypto_stage stage;
	uint32_t control=0,conf=RK_CRYPTO_BYTESWAP_BTFIFO|
		RK_CRYPTO_BYTESWAP_BRFIFO;
	size_t block,iv_length=0;
	uint8_t next_iv[CRYPTO_AES_BLOCK_SIZE];
	bool aes,cbc;
	int result;
	if(!r->length)return 0;
	aes=r->algorithm==CRYPTO_ALGORITHM_AES_ECB||
		r->algorithm==CRYPTO_ALGORITHM_AES_CBC;
	cbc=r->algorithm==CRYPTO_ALGORITHM_AES_CBC||
		r->algorithm==CRYPTO_ALGORITHM_DES_CBC||
		r->algorithm==CRYPTO_ALGORITHM_3DES_CBC;
	block=aes?CRYPTO_AES_BLOCK_SIZE:CRYPTO_DES_BLOCK_SIZE;
	if(r->length%block)return EINVAL;
	iv_length=cbc?block:0;
	if(cbc&&!r->encrypt)memcpy(next_iv,(const uint8_t*)r->src+r->length-block,block);
	if((result=rk_stage_allocate(rk,&stage,r->length,true))!=0)return result;
	memcpy(stage.input,r->src,r->length);
	rk_write(rk,RK_CRYPTO_INTENA,0);
	rk_write(rk,RK_CRYPTO_INTSTS,RK_CRYPTO_ALL_INTERRUPTS);
	if(aes){
		control=RK_CRYPTO_AES_FIFO_MODE|RK_CRYPTO_AES_KEY_CHANGE|
			RK_CRYPTO_AES_BYTESWAP_KEY|RK_CRYPTO_AES_BYTESWAP_IV;
		if(cbc)control|=RK_CRYPTO_AES_CBC_MODE;
		if(r->key_length==24U)control|=RK_CRYPTO_AES_192BIT_KEY;
		else if(r->key_length==32U)control|=RK_CRYPTO_AES_256BIT_KEY;
		if(!r->encrypt)control|=RK_CRYPTO_AES_DEC;
		rk_write(rk,RK_CRYPTO_AES_CTRL,control);
		rk_write_bytes(rk,RK_CRYPTO_AES_KEY_0,r->key,r->key_length);
		if(cbc)rk_write_bytes(rk,RK_CRYPTO_AES_IV_0,r->iv,iv_length);
	}else{
		control=RK_CRYPTO_TDES_FIFO_MODE|RK_CRYPTO_TDES_BYTESWAP_KEY|
			RK_CRYPTO_TDES_BYTESWAP_IV;
		if(cbc)control|=RK_CRYPTO_TDES_CHAINMODE_CBC;
		if(r->algorithm==CRYPTO_ALGORITHM_3DES_ECB||r->algorithm==CRYPTO_ALGORITHM_3DES_CBC)
			control|=RK_CRYPTO_TDES_SELECT;
		if(!r->encrypt)control|=RK_CRYPTO_TDES_DEC;
		rk_write(rk,RK_CRYPTO_TDES_CTRL,control);
		rk_write_bytes(rk,RK_CRYPTO_TDES_KEY1_0,r->key,r->key_length);
		if(cbc)rk_write_bytes(rk,RK_CRYPTO_TDES_IV_0,r->iv,iv_length);
		conf|=RK_CRYPTO_DESSEL;
	}
	rk_write(rk,RK_CRYPTO_CONF,conf);
	rk_write(rk,RK_CRYPTO_BRDMAS,(uint32_t)stage.input_dma);
	rk_write(rk,RK_CRYPTO_BRDMAL,(uint32_t)(r->length/4U));
	rk_write(rk,RK_CRYPTO_BTDMAS,(uint32_t)stage.output_dma);
	mem_barrier();
	rk_write(rk,RK_CRYPTO_CTRL,RK_CRYPTO_BLOCK_START|(RK_CRYPTO_BLOCK_START<<16));
	result=rk_wait_dma(rk,RK_CRYPTO_BCDMA_DONE_INT,RK_CRYPTO_BCDMA_ERR_INT);
	if(!result){
		memcpy(r->dst,stage.output,r->length);
		if(cbc){
			if(r->encrypt)memcpy(next_iv,stage.output+r->length-block,block);
			memcpy(r->iv,next_iv,block);
		}
	}
	rk_crypto_clear_cipher_state(rk);
	memzero(next_iv,sizeof(next_iv));
	rk_stage_free(rk,&stage);
	return result;
}

static const uint8_t rk_md5_empty[CRYPTO_MD5_DIGEST_SIZE]={
	0xd4,0x1d,0x8c,0xd9,0x8f,0x00,0xb2,0x04,
	0xe9,0x80,0x09,0x98,0xec,0xf8,0x42,0x7e,
};
static const uint8_t rk_sha1_empty[CRYPTO_SHA1_DIGEST_SIZE]={
	0xda,0x39,0xa3,0xee,0x5e,0x6b,0x4b,0x0d,0x32,0x55,
	0xbf,0xef,0x95,0x60,0x18,0x90,0xaf,0xd8,0x07,0x09,
};
static const uint8_t rk_sha256_empty[CRYPTO_SHA256_DIGEST_SIZE]={
	0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,
	0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
	0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,
	0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55,
};

static int rk_submit_empty_hash(crypto_request*r){
	const uint8_t*digest;
	size_t length;
	switch(r->algorithm){
		case CRYPTO_ALGORITHM_MD5:
			digest=rk_md5_empty,length=sizeof(rk_md5_empty);break;
		case CRYPTO_ALGORITHM_SHA1:
			digest=rk_sha1_empty,length=sizeof(rk_sha1_empty);break;
		case CRYPTO_ALGORITHM_SHA256:
			digest=rk_sha256_empty,length=sizeof(rk_sha256_empty);break;
		default:return EINVAL;
	}
	memcpy(r->digest,digest,length);
	return 0;
}

static int rk_submit_hash(rk_crypto*rk,crypto_request*r){
	rk_crypto_stage stage;
	uint32_t mode;
	size_t digest_length;
	int result;
	if(!r->length)return rk_submit_empty_hash(r);
	switch(r->algorithm){
		case CRYPTO_ALGORITHM_MD5:
			mode=RK_CRYPTO_HASH_MD5,digest_length=CRYPTO_MD5_DIGEST_SIZE;break;
		case CRYPTO_ALGORITHM_SHA1:
			mode=RK_CRYPTO_HASH_SHA1,digest_length=CRYPTO_SHA1_DIGEST_SIZE;break;
		case CRYPTO_ALGORITHM_SHA256:
			mode=RK_CRYPTO_HASH_SHA256,digest_length=CRYPTO_SHA256_DIGEST_SIZE;break;
		default:return EINVAL;
	}
	if((result=rk_stage_allocate(rk,&stage,r->length,false))!=0)return result;
	memcpy(stage.input,r->src,r->length);
	rk_write(rk,RK_CRYPTO_CTRL,rk_read(rk,RK_CRYPTO_CTRL)|RK_CRYPTO_HASH_FLUSH|RK_CRYPTO_WRITE_MASK);
	rk_write(rk,RK_CRYPTO_CTRL,(rk_read(rk,RK_CRYPTO_CTRL)&~RK_CRYPTO_HASH_FLUSH)|RK_CRYPTO_WRITE_MASK);
	for(unsigned i=0;i<8U;i++)rk_write(rk,RK_CRYPTO_HASH_DOUT_0+i*4U,0);
	rk_write(rk,RK_CRYPTO_INTENA,0);
	rk_write(rk,RK_CRYPTO_INTSTS,RK_CRYPTO_ALL_INTERRUPTS);
	rk_write(rk,RK_CRYPTO_HASH_CTRL,mode|RK_CRYPTO_HASH_SWAP_DO);
	rk_write(rk,RK_CRYPTO_CONF,RK_CRYPTO_BYTESWAP_HRFIFO|RK_CRYPTO_BYTESWAP_BRFIFO|RK_CRYPTO_BYTESWAP_BTFIFO);
	rk_write(rk,RK_CRYPTO_HASH_MSG_LEN,(uint32_t)r->length);
	rk_write(rk,RK_CRYPTO_HRDMAS,(uint32_t)stage.input_dma);
	rk_write(rk,RK_CRYPTO_HRDMAL,(uint32_t)(round_up(r->length,4U)/4U));
	mem_barrier();
	rk_write(rk,RK_CRYPTO_CTRL,RK_CRYPTO_HASH_START|(RK_CRYPTO_HASH_START<<16));
	result=rk_wait_dma(rk,RK_CRYPTO_HRDMA_DONE_INT,RK_CRYPTO_HRDMA_ERR_INT);
	if(!result)result=rk_poll_mask(rk,RK_CRYPTO_HASH_STS,UINT32_MAX,0,RK_CRYPTO_HASH_TIMEOUT_US);
	if(!result)for(unsigned i=0;i<digest_length/4U;i++)
		rk_store_le32(r->digest+i*4U,rk_read(rk,RK_CRYPTO_HASH_DOUT_0+i*4U));
	rk_stage_free(rk,&stage);
	return result;
}

static int rk_submit(crypto_provider*provider,crypto_request*r){
	rk_crypto*rk=provider?provider->private:NULL;
	int result;
	if(!rk||!r||!rk_accepts(provider,r))return EINVAL;
	if((result=mutex_lock(&rk->hardware_lock))!=0)return result;
	if(rk_is_cipher(r->algorithm))result=rk_submit_cipher(rk,r);
	else result=rk_submit_hash(rk,r);
	mutex_unlock(&rk->hardware_lock);
	return result;
}

const crypto_provider_ops rk_crypto_ops={
	.supports=rk_supports,
	.accepts=rk_accepts,
	.submit=rk_submit,
};

static int rk_rng_read(hwrng_device*core,void*buffer,size_t maximum,size_t*actual){
	rk_crypto*rk=core?core->private:NULL;
	uint8_t*out=buffer;
	size_t count,done=0;
	uint32_t value;
	int result;
	if(unlikely(!rk||!buffer||!maximum||!actual))return EINVAL;
	*actual=0,count=MIN(maximum,(size_t)RK_CRYPTO_MAX_TRNG_BYTES);
	if((result=mutex_lock(&rk->hardware_lock))!=0)return result;
	rk_write(rk,RK_CRYPTO_TRNG_CTRL,RK_CRYPTO_OSC_ENABLE|RK_CRYPTO_RNG_SAMPLE);
	rk_write(rk,RK_CRYPTO_CTRL,RK_CRYPTO_TRNG_START|(RK_CRYPTO_TRNG_START<<16));
	mem_barrier();
	result=rk_poll_mask(rk,RK_CRYPTO_CTRL,RK_CRYPTO_TRNG_START,0,RK_CRYPTO_TRNG_TIMEOUT_US);
	while(!result&&done<count){
		size_t chunk=MIN(count-done,sizeof(value));
		value=rk_read(rk,RK_CRYPTO_TRNG_DOUT_0+(unsigned)done);
		memcpy(out+done,&value,chunk),done+=chunk;
	}
	rk_write(rk,RK_CRYPTO_CTRL,RK_CRYPTO_TRNG_START<<16);
	mutex_unlock(&rk->hardware_lock);
	if(!result)*actual=done;
	return result;
}

const hwrng_ops rk_rng_ops={.read=rk_rng_read};
