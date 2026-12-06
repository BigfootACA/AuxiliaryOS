/* SPDX-License-Identifier: GPL-2.0-only */
#include"fscrypt-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define AES_BLOCK CRYPTO_AES_BLOCK_SIZE
#define NOKEY_HASH_BYTES 8U
#define NOKEY_RAW_SIZE (NOKEY_HASH_BYTES+FSCRYPT_NOKEY_PREFIX_SIZE+FSCRYPT_NOKEY_DIGEST_SIZE)

static const char base64url[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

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

static int nokey_digest(const uint8_t*ciphertext,size_t length,uint8_t digest[32]){
	crypto_request request={.algorithm=CRYPTO_ALGORITHM_SHA256,
		.src=ciphertext+FSCRYPT_NOKEY_PREFIX_SIZE,.length=length-FSCRYPT_NOKEY_PREFIX_SIZE,
		.digest=digest,.digest_length=FSCRYPT_NOKEY_DIGEST_SIZE};
	return crypto_submit_provider("software-hmac",&request);
}

int fscrypt_fname_to_nokey(const void*ciphertext,size_t length,uint32_t hash,
	uint32_t minor_hash,char*name,size_t capacity){
	uint8_t raw[NOKEY_RAW_SIZE];
	size_t used=0,size=NOKEY_HASH_BYTES+MIN(length,(size_t)FSCRYPT_NOKEY_PREFIX_SIZE);
	unsigned bits=0;
	uint32_t acc=0;
	if(!ciphertext||!name||length<AES_BLOCK)return EINVAL;
	fscrypt_put_le32(raw,hash);
	fscrypt_put_le32(raw+4,minor_hash);
	memcpy(raw+NOKEY_HASH_BYTES,ciphertext,size-NOKEY_HASH_BYTES);
	if(length>FSCRYPT_NOKEY_PREFIX_SIZE){
		int r=nokey_digest(ciphertext,length,raw+size);
		if(r)return r;
		size+=FSCRYPT_NOKEY_DIGEST_SIZE;
	}
	if(capacity<=(size*8+5)/6)return ENOBUFS;
	for(size_t i=0;i<size;i++){
		acc=(acc<<8)|raw[i];
		bits+=8;
		while(bits>=6){
			bits-=6;
			name[used++]=base64url[(acc>>bits)&63U];
		}
	}
	if(bits)name[used++]=base64url[(acc<<(6-bits))&63U];
	name[used]=0;
	return 0;
}

static uint32_t get_le32(const uint8_t*p){
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

int fscrypt_fname_from_nokey(const char*name,size_t length,fscrypt_nokey_name*out){
	uint8_t raw[NOKEY_RAW_SIZE];
	uint32_t acc=0;
	unsigned bits=0;
	size_t size=0;
	if(!name||!out)return EINVAL;
	if(length>FSCRYPT_NOKEY_NAME_MAX||length%4==1)return ENOENT;
	for(size_t i=0;i<length;i++){
		const char*p=strchr(base64url,name[i]);
		if(!p||!name[i])return ENOENT;
		acc=(acc<<6)|(uint32_t)(p-base64url);
		bits+=6;
		if(bits>=8){
			bits-=8;
			raw[size++]=(uint8_t)(acc>>bits);
		}
	}
	if((acc&((1U<<bits)-1))||size<NOKEY_HASH_BYTES+AES_BLOCK||
		(size>NOKEY_HASH_BYTES+FSCRYPT_NOKEY_PREFIX_SIZE&&size!=NOKEY_RAW_SIZE))return ENOENT;
	memset(out,0,sizeof(*out));
	out->hash=get_le32(raw);
	out->minor_hash=get_le32(raw+4);
	out->abbreviated=size==NOKEY_RAW_SIZE;
	out->prefix_length=MIN(size-NOKEY_HASH_BYTES,(size_t)FSCRYPT_NOKEY_PREFIX_SIZE);
	memcpy(out->prefix,raw+NOKEY_HASH_BYTES,out->prefix_length);
	if(out->abbreviated)memcpy(out->digest,raw+NOKEY_HASH_BYTES+FSCRYPT_NOKEY_PREFIX_SIZE,
		sizeof(out->digest));
	return 0;
}

int fscrypt_fname_match_nokey(const fscrypt_nokey_name*name,const void*ciphertext,
	size_t length,bool*match){
	uint8_t digest[FSCRYPT_NOKEY_DIGEST_SIZE];
	int r;
	if(!name||!ciphertext||!match||name->prefix_length<AES_BLOCK||
		name->prefix_length>sizeof(name->prefix))return EINVAL;
	if(name->abbreviated&&name->prefix_length!=sizeof(name->prefix))return EINVAL;
	*match=false;
	if(!name->abbreviated){
		*match=length==name->prefix_length&&!memcmp(name->prefix,ciphertext,length);
		return 0;
	}
	if(length<=FSCRYPT_NOKEY_PREFIX_SIZE||memcmp(name->prefix,ciphertext,sizeof(name->prefix)))return 0;
	r=nokey_digest(ciphertext,length,digest);
	if(!r)*match=!memcmp(name->digest,digest,sizeof(digest));
	return r;
}
