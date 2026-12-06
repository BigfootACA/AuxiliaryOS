/* SPDX-License-Identifier: GPL-2.0-only */
#include"fscrypt-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define AES_BLOCK CRYPTO_AES_BLOCK_SIZE
#define NOKEY_PREFIX 149U

static int aes(const fscrypt_inode_info*info,crypto_algorithm algorithm,
	uint8_t*data,size_t length,uint8_t*iv,bool encrypt){
	crypto_request request={.algorithm=algorithm,.encrypt=encrypt,.key=info->key,
		.key_length=32,.iv=iv,.iv_length=iv?AES_BLOCK:0,.src=data,.dst=data,.length=length};
	return crypto_submit_provider("software-aes",&request);
}

/* Linux uses CBC-CS3, including the last-two-block swap at aligned lengths. */
static int cts(const fscrypt_inode_info*info,uint8_t*data,size_t size,bool encrypt){
	uint8_t iv[AES_BLOCK],chain[AES_BLOCK],block[AES_BLOCK];
	size_t offset=(size-1)&~(size_t)(AES_BLOCK-1);
	size_t tail=size-offset;
	int r=fscrypt_generate_iv(info,0,iv);
	if(r)return r;
	if(size==AES_BLOCK)return aes(info,CRYPTO_ALGORITHM_AES_CBC,data,size,iv,encrypt);
	uint8_t*last=data+offset-AES_BLOCK;
	if(encrypt){
		r=aes(info,CRYPTO_ALGORITHM_AES_CBC,data,offset,iv,true);
		if(r)goto out;
		memcpy(block,last,AES_BLOCK);
		for(size_t i=0;i<tail;i++)block[i]^=data[offset+i];
		r=aes(info,CRYPTO_ALGORITHM_AES_ECB,block,AES_BLOCK,NULL,true);
		if(!r){
			memcpy(data+offset,last,tail);
			memcpy(last,block,AES_BLOCK);
		}
	}else{
		memcpy(chain,last==data?iv:last-AES_BLOCK,AES_BLOCK);
		if(last!=data&&(r=aes(info,CRYPTO_ALGORITHM_AES_CBC,data,last-data,iv,false)))goto out;
		memcpy(block,last,AES_BLOCK);
		r=aes(info,CRYPTO_ALGORITHM_AES_ECB,block,AES_BLOCK,NULL,false);
		if(r)goto out;
		for(size_t i=0;i<tail;i++){
			uint8_t stolen=data[offset+i];
			data[offset+i]=block[i]^stolen;
			block[i]=stolen;
		}
		r=aes(info,CRYPTO_ALGORITHM_AES_ECB,block,AES_BLOCK,NULL,false);
		if(!r)for(size_t i=0;i<AES_BLOCK;i++)last[i]=block[i]^chain[i];
	}
out:
	crypto_memzero(block,sizeof(block));
	crypto_memzero(chain,sizeof(chain));
	return r;
}

int fscrypt_fname_encrypted_size(const fscrypt_policy_info*policy,size_t length,
	size_t maximum,size_t*out){
	if(!policy||!out||!length)return EINVAL;
	if(length>maximum||maximum<AES_BLOCK)return ENAMETOOLONG;
	size_t alignment=4U<<(policy->flags&FSCRYPT_POLICY_FLAGS_PAD_MASK);
	length=MAX(length,(size_t)AES_BLOCK);
	if(length>SIZE_MAX-(alignment-1))return EOVERFLOW;
	*out=MIN((length+alignment-1)&~(alignment-1),maximum);
	return 0;
}

int fscrypt_fname_encrypt(const fscrypt_inode_info*info,const void*plaintext,size_t length,
	void*ciphertext,size_t capacity,size_t*used){
	size_t size,alignment;
	int r;
	if(!info)return ENOKEY;
	if(info->contents||!plaintext||!ciphertext||!used||!length)return EINVAL;
	if(length>capacity||capacity<AES_BLOCK)return ENAMETOOLONG;
	alignment=4U<<(info->flags&FSCRYPT_POLICY_FLAGS_PAD_MASK);
	size=MAX(length,(size_t)AES_BLOCK);
	if(size>SIZE_MAX-(alignment-1))return EOVERFLOW;
	size=MIN((size+alignment-1)&~(alignment-1),capacity);
	memmove(ciphertext,plaintext,length);
	memset((uint8_t*)ciphertext+length,0,size-length);
	r=cts(info,ciphertext,size,true);
	if(r)crypto_memzero(ciphertext,size);
	else *used=size;
	return r;
}

int fscrypt_fname_decrypt(const fscrypt_inode_info*info,const void*ciphertext,size_t size,
	void*plaintext,size_t capacity,size_t*used){
	int r;
	uint8_t*buffer=plaintext;
	if(!info)return ENOKEY;
	if(info->contents||!ciphertext||!plaintext||!used||size<AES_BLOCK)return EINVAL;
	if(size>capacity)return ENOBUFS;
	memmove(buffer,ciphertext,size);
	r=cts(info,buffer,size,false);
	if(!r){
		size_t length=strnlen((const char*)buffer,size);
		if(!length)r=EUCLEAN;
		for(size_t i=length;i<size;i++)if(buffer[i]){r=EUCLEAN;break;}
		if(!r)*used=length;
	}
	if(r)crypto_memzero(buffer,size);
	return r;
}

int fscrypt_fname_to_nokey(const void*ciphertext,size_t length,uint32_t hash,
	uint32_t minor_hash,char*name,size_t capacity){
	static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	uint8_t raw[8+NOKEY_PREFIX+CRYPTO_SHA256_DIGEST_SIZE];
	size_t used=0,size=8+MIN(length,(size_t)NOKEY_PREFIX);
	unsigned bits=0;
	uint32_t acc=0;
	if(!ciphertext||!name||length<AES_BLOCK)return EINVAL;
	fscrypt_put_le32(raw,hash);
	fscrypt_put_le32(raw+4,minor_hash);
	memcpy(raw+8,ciphertext,size-8);
	if(length>NOKEY_PREFIX){
		crypto_request request={.algorithm=CRYPTO_ALGORITHM_SHA256,
			.src=(const uint8_t*)ciphertext+NOKEY_PREFIX,.length=length-NOKEY_PREFIX,
			.digest=raw+size,.digest_length=CRYPTO_SHA256_DIGEST_SIZE};
		int r=crypto_submit_provider("software-hmac",&request);
		if(r)return r;
		size+=CRYPTO_SHA256_DIGEST_SIZE;
	}
	if(capacity<=(size*8+5)/6)return ENOBUFS;
	for(size_t i=0;i<size;i++){
		acc=(acc<<8)|raw[i];
		bits+=8;
		while(bits>=6){
			bits-=6;
			name[used++]=alphabet[(acc>>bits)&63U];
		}
	}
	if(bits)name[used++]=alphabet[(acc<<(6-bits))&63U];
	name[used]=0;
	return 0;
}
