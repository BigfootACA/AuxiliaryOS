/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/crypt/crypto.h>

void crypto_memzero(void*data,size_t len){
	volatile uint8_t*p=data;
	while(len--)*p++=0;
}

bool crypto_memneq(const void*left,const void*right,size_t len){
	const uint8_t*a=left,*b=right;
	volatile uint8_t diff=0;
	while(len--)diff|=*a++^*b++;
	return diff!=0;
}

static spinlock crypto_lock=spinlock_initiator;
static crypto_provider*crypto_providers;

static const char*const crypto_names[CRYPTO_ALGORITHM_MAX]={
	[CRYPTO_ALGORITHM_AES_ECB]="ecb(aes)",
	[CRYPTO_ALGORITHM_AES_CBC]="cbc(aes)",
	[CRYPTO_ALGORITHM_AES_CTR]="ctr(aes)",
	[CRYPTO_ALGORITHM_AES_XTS]="xts(aes)",
	[CRYPTO_ALGORITHM_DES_ECB]="ecb(des)",
	[CRYPTO_ALGORITHM_DES_CBC]="cbc(des)",
	[CRYPTO_ALGORITHM_3DES_ECB]="ecb(des3_ede)",
	[CRYPTO_ALGORITHM_3DES_CBC]="cbc(des3_ede)",
	[CRYPTO_ALGORITHM_SHA1]="sha1",
	[CRYPTO_ALGORITHM_SHA256]="sha256",
	[CRYPTO_ALGORITHM_HMAC_SHA1]="hmac(sha1)",
	[CRYPTO_ALGORITHM_HMAC_SHA256]="hmac(sha256)",
	[CRYPTO_ALGORITHM_HMAC_SHA384]="hmac(sha384)",
	[CRYPTO_ALGORITHM_HMAC_SHA512]="hmac(sha512)",
	[CRYPTO_ALGORITHM_AUTHENC_SHA1_DES_CBC]="authenc(hmac(sha1),cbc(des))",
	[CRYPTO_ALGORITHM_AUTHENC_SHA1_3DES_CBC]="authenc(hmac(sha1),cbc(des3_ede))",
	[CRYPTO_ALGORITHM_AUTHENC_SHA256_DES_CBC]="authenc(hmac(sha256),cbc(des))",
	[CRYPTO_ALGORITHM_AUTHENC_SHA256_3DES_CBC]="authenc(hmac(sha256),cbc(des3_ede))",
	[CRYPTO_ALGORITHM_AUTHENC_SHA256_AES_CBC]="authenc(hmac(sha256),cbc(aes))",
	[CRYPTO_ALGORITHM_AES_CCM]="ccm(aes)",
	[CRYPTO_ALGORITHM_AES_CCM_RFC4309]="rfc4309(ccm(aes))",
	[CRYPTO_ALGORITHM_AES_GCM]="gcm(aes)",
	[CRYPTO_ALGORITHM_AES_CMAC]="cmac(aes)",
	[CRYPTO_ALGORITHM_AES_KW]="kw(aes)",
	[CRYPTO_ALGORITHM_MD5]="md5",
	[CRYPTO_ALGORITHM_SHA224]="sha224",
	[CRYPTO_ALGORITHM_SHA384]="sha384",
	[CRYPTO_ALGORITHM_SHA512]="sha512",
};

const char*crypto_algorithm_name(crypto_algorithm algorithm){
	if(algorithm<=CRYPTO_ALGORITHM_INVALID||algorithm>=CRYPTO_ALGORITHM_MAX)
		return NULL;
	return crypto_names[algorithm];
}

static bool aes_key_size(size_t size){
	return size==16||size==24||size==32;
}

static bool algorithm_is_hash(crypto_algorithm algorithm){
	return (algorithm>=CRYPTO_ALGORITHM_SHA1&&
			algorithm<=CRYPTO_ALGORITHM_HMAC_SHA512)||
		algorithm==CRYPTO_ALGORITHM_MD5||
		algorithm==CRYPTO_ALGORITHM_SHA224||
		algorithm==CRYPTO_ALGORITHM_SHA384||
		algorithm==CRYPTO_ALGORITHM_SHA512;
}

static bool algorithm_is_aead(crypto_algorithm algorithm){
	return algorithm>=CRYPTO_ALGORITHM_AUTHENC_SHA1_DES_CBC&&
		algorithm<=CRYPTO_ALGORITHM_AES_GCM;
}

int crypto_request_validate(const crypto_request*r){
	size_t block=1,digest=0;
	if(unlikely(!r||!crypto_algorithm_name(r->algorithm)))RET(EINVAL);
	if(unlikely(r->associated_data_length&&!r->associated_data))RET(EINVAL);
	if(unlikely(r->length&&!r->src))RET(EINVAL);
	if(algorithm_is_hash(r->algorithm)){
		switch(r->algorithm){
			case CRYPTO_ALGORITHM_MD5:digest=CRYPTO_MD5_DIGEST_SIZE;break;
			case CRYPTO_ALGORITHM_SHA1:
			case CRYPTO_ALGORITHM_HMAC_SHA1:
				digest=CRYPTO_SHA1_DIGEST_SIZE;break;
			case CRYPTO_ALGORITHM_SHA224:
				digest=CRYPTO_SHA224_DIGEST_SIZE;break;
			case CRYPTO_ALGORITHM_SHA384:
			case CRYPTO_ALGORITHM_HMAC_SHA384:
				digest=CRYPTO_SHA384_DIGEST_SIZE;break;
			case CRYPTO_ALGORITHM_SHA512:
			case CRYPTO_ALGORITHM_HMAC_SHA512:
				digest=CRYPTO_SHA512_DIGEST_SIZE;break;
			default:digest=CRYPTO_SHA256_DIGEST_SIZE;break;
		}
		if(unlikely(!r->digest||r->digest_length<digest||r->dst||r->iv||r->tag||r->associated_data_length))RET(EINVAL);
		if(r->algorithm>=CRYPTO_ALGORITHM_HMAC_SHA1&&r->algorithm<=CRYPTO_ALGORITHM_HMAC_SHA512)
			if(unlikely(!r->auth_key||!r->auth_key_length))RET(EINVAL);
		return 0;
	}
	if(unlikely(r->length&&!r->dst&&r->algorithm!=CRYPTO_ALGORITHM_AES_CMAC))RET(EINVAL);
	switch(r->algorithm){
		case CRYPTO_ALGORITHM_AES_ECB:
			block=16;
			if(unlikely(!aes_key_size(r->key_length)||r->iv))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_CBC:
			block=16;
			if(unlikely(!aes_key_size(r->key_length)||!r->iv||r->iv_length!=16))
				RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_CTR:
			if(unlikely(!aes_key_size(r->key_length)||!r->iv||r->iv_length!=16))
				RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_XTS:
			block=16;
			if(unlikely((r->key_length!=32&&r->key_length!=64)||!r->iv||r->iv_length!=16||r->length<16))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_DES_ECB:
			block=8;
			if(unlikely(r->key_length!=8||r->iv))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_DES_CBC:
			block=8;
			if(unlikely(r->key_length!=8||!r->iv||r->iv_length!=8))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_3DES_ECB:
			block=8;
			if(unlikely(r->key_length!=24||r->iv))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_3DES_CBC:
			block=8;
			if(unlikely(r->key_length!=24||!r->iv||r->iv_length!=8))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AUTHENC_SHA1_DES_CBC:
		case CRYPTO_ALGORITHM_AUTHENC_SHA256_DES_CBC:
			block=8,digest=r->algorithm==CRYPTO_ALGORITHM_AUTHENC_SHA1_DES_CBC?
				20:32;
			if(unlikely(r->key_length!=8||!r->iv||r->iv_length!=8))RET(EINVAL);
			goto authenc;
		case CRYPTO_ALGORITHM_AUTHENC_SHA1_3DES_CBC:
		case CRYPTO_ALGORITHM_AUTHENC_SHA256_3DES_CBC:
			block=8,digest=r->algorithm==CRYPTO_ALGORITHM_AUTHENC_SHA1_3DES_CBC?
				20:32;
			if(unlikely(r->key_length!=24||!r->iv||r->iv_length!=8))RET(EINVAL);
			goto authenc;
		case CRYPTO_ALGORITHM_AUTHENC_SHA256_AES_CBC:
			block=16,digest=32;
			if(unlikely(!aes_key_size(r->key_length)||!r->iv||r->iv_length!=16))
				RET(EINVAL);
authenc:
			if(unlikely(!r->auth_key||!r->auth_key_length||!r->tag||!r->tag_length||r->tag_length>digest))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_CCM:
			if(unlikely(!aes_key_size(r->key_length)||!r->iv||r->iv_length!=16||!r->tag||r->tag_length<4||r->tag_length>16||r->tag_length%2))
				RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_CCM_RFC4309:
			if(unlikely((r->key_length!=19&&r->key_length!=27&&r->key_length!=35)||!r->iv||r->iv_length!=8||!r->tag))RET(EINVAL);
			if(unlikely(r->tag_length!=8&&r->tag_length!=12&&r->tag_length!=16))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_GCM:
			if(unlikely(!aes_key_size(r->key_length)||!r->iv||!r->iv_length||r->iv_length>16||!r->tag||r->tag_length<4||r->tag_length>16))RET(EINVAL);
			break;
		case CRYPTO_ALGORITHM_AES_CMAC:
			if(unlikely(!r->key||!aes_key_size(r->key_length)||(!r->src&&r->length)||!r->digest||r->digest_length<16||r->dst||r->iv||r->tag||r->associated_data_length))RET(EINVAL);
			return 0;
		case CRYPTO_ALGORITHM_AES_KW:
			if(unlikely(!r->key||!aes_key_size(r->key_length)||!r->src||!r->dst||r->length<16||r->length%8||
				(!r->encrypt&&r->length<24)||r->output_length!=((r->encrypt)?r->length+8:r->length-8)))RET(EINVAL);
			return 0;
		default:RET(EINVAL);
	}
	if(unlikely(!r->key||!r->key_length||r->length%block))RET(EINVAL);
	if(!algorithm_is_aead(r->algorithm)&&unlikely(r->auth_key||r->tag||r->associated_data_length))RET(EINVAL);
	if(unlikely(r->associated_data_length>SIZE_MAX-r->length||r->tag_length>SIZE_MAX-r->associated_data_length-r->length))RET(EOVERFLOW);
	return 0;
}

int crypto_provider_register(crypto_provider*p){
	crypto_provider**at;
	if(unlikely(!p||!p->name||!p->ops||!p->ops->supports||!p->ops->submit))
		RET(EINVAL);
	spinlock_lock(&crypto_lock);
	for(at=&crypto_providers;*at;at=&(*at)->next)if(*at==p){
		spinlock_unlock(&crypto_lock);
		RET(EEXIST);
	}
	mutex_init(&p->request_lock,p->name);
	p->users=0,p->removing=false,p->registered=true;
	at=&crypto_providers;
	while(*at&&(*at)->priority>=p->priority)at=&(*at)->next;
	p->next=*at,*at=p;
	spinlock_unlock(&crypto_lock);
	return 0;
}

int crypto_provider_unregister(crypto_provider*p){
	crypto_provider**at;
	if(unlikely(!p)){
		crypto_software_aes_xts_cache_flush();
		RET(EINVAL);
	}
	spinlock_lock(&crypto_lock);
	for(at=&crypto_providers;*at&&*at!=p;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&crypto_lock);
		crypto_software_aes_xts_cache_flush();
		return p->registered?ENOENT:0;
	}
	p->removing=true;
	if(p->users){
		spinlock_unlock(&crypto_lock);
		crypto_software_aes_xts_cache_flush();
		RET(EBUSY);
	}
	*at=p->next,p->next=NULL,p->registered=false;
	spinlock_unlock(&crypto_lock);
	crypto_software_aes_xts_cache_flush();
	return 0;
}

static bool crypto_provider_matches(crypto_provider*p,const char*name,
	const crypto_request*r){
	return p->registered&&!p->removing&&(!name||!strcmp(name,p->name))&&
		p->ops->supports(p,r->algorithm)&&(!p->ops->accepts||p->ops->accepts(p,r));
}

unsigned crypto_provider_names(char(*names)[64],unsigned capacity){
	unsigned n=0;
	spinlock_lock(&crypto_lock);
	for(crypto_provider*p=crypto_providers;p&&n<capacity;p=p->next)
		if(p->registered&&!p->removing&&strlen(p->name)<64)strlcpy(names[n++],p->name,64);
	spinlock_unlock(&crypto_lock);
	return n;
}

int crypto_submit_provider(const char*name,crypto_request*r){
	crypto_provider*p,*next;
	int result;
	bool retry;
	if(unlikely((result=crypto_request_validate(r))!=0))return result;
	spinlock_lock(&crypto_lock);
	for(p=crypto_providers;p&&!crypto_provider_matches(p,name,r);p=p->next);
	if(!p){
		spinlock_unlock(&crypto_lock);
		RET(ENOTSUP);
	}
	if(unlikely(p->users==UINT_MAX)){
		spinlock_unlock(&crypto_lock);
		RET(EOVERFLOW);
	}
	p->users++;
	spinlock_unlock(&crypto_lock);
	for(;;){
		crypto_request request=*r;
		if((result=mutex_lock(&p->request_lock))==0){
			result=p->ops->submit(p,&request);
			mutex_unlock(&p->request_lock);
			/* ENOTSUP discards provider request changes before fallback. */
			if(result!=ENOTSUP)*r=request;
		}
		retry=false;
		spinlock_lock(&crypto_lock);
		if(result==ENOTSUP&&!name)
			for(next=p->next;next;next=next->next)
				if(crypto_provider_matches(next,NULL,r)){
					if(unlikely(next->users==UINT_MAX)){result=EOVERFLOW;break;}
					next->users++;
					WARN_ON(!p->users);
					if(p->users)p->users--;
					p=next;retry=true;break;
				}
		if(retry){
			spinlock_unlock(&crypto_lock);
			continue;
		}
		WARN_ON(!p->users);
		if(p->users)p->users--;
		spinlock_unlock(&crypto_lock);
		return result;
	}
}

int crypto_submit(crypto_request*r){
	return crypto_submit_provider(NULL,r);
}
