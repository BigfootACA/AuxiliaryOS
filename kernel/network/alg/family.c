/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<linux/if_alg.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/net/socket.h>
#include<kernel/crypt/hash.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>

#define ALG_MAX_INPUT (1U<<20)

typedef struct alg_state{
	mutex lock;
	char type[15],name[65];
	crypto_algorithm algorithm;
	uint8_t*key,*input,*output;
	size_t key_len,input_len,output_len,output_pos;
	uint32_t auth_size,assoc_len;
	uint8_t iv[32];
	size_t iv_len;
	int op,pending_error;
	crypto_hash*hash;
	bool final;
	/* A bound socket and the sockets accepted from it, which keep it bound as it is. */
	unsigned*users;
	bool accepted;
#ifdef CONFIG_SELFTEST
	unsigned test_fail_alloc;
#endif
}alg_state;

typedef struct alg_cmsg_state{
	int op;
	uint32_t assoc_len;
	uint8_t iv[32];
	size_t iv_len;
}alg_cmsg_state;

static crypto_algorithm alg_hash(const char*n){
	if(!strcmp(n,"md5"))return CRYPTO_ALGORITHM_MD5;
	if(!strcmp(n,"sha1"))return CRYPTO_ALGORITHM_SHA1;
	if(!strcmp(n,"sha224"))return CRYPTO_ALGORITHM_SHA224;
	if(!strcmp(n,"sha256"))return CRYPTO_ALGORITHM_SHA256;
	if(!strcmp(n,"sha384"))return CRYPTO_ALGORITHM_SHA384;
	if(!strcmp(n,"sha512"))return CRYPTO_ALGORITHM_SHA512;
	if(!strcmp(n,"hmac(sha1)"))return CRYPTO_ALGORITHM_HMAC_SHA1;
	if(!strcmp(n,"hmac(sha256)"))return CRYPTO_ALGORITHM_HMAC_SHA256;
	if(!strcmp(n,"hmac(sha384)"))return CRYPTO_ALGORITHM_HMAC_SHA384;
	if(!strcmp(n,"hmac(sha512)"))return CRYPTO_ALGORITHM_HMAC_SHA512;
	if(!strcmp(n,"cmac(aes)"))return CRYPTO_ALGORITHM_AES_CMAC;
	return CRYPTO_ALGORITHM_INVALID;
}

static crypto_algorithm alg_cipher(const char*n){
	if(!strcmp(n,"ecb(aes)"))return CRYPTO_ALGORITHM_AES_ECB;
	if(!strcmp(n,"cbc(aes)"))return CRYPTO_ALGORITHM_AES_CBC;
	if(!strcmp(n,"ctr(aes)"))return CRYPTO_ALGORITHM_AES_CTR;
	if(!strcmp(n,"cmac(aes)"))return CRYPTO_ALGORITHM_AES_CMAC;
	if(!strcmp(n,"kw(aes)"))return CRYPTO_ALGORITHM_AES_KW;
	if(!strcmp(n,"gcm(aes)"))return CRYPTO_ALGORITHM_AES_GCM;
	if(!strcmp(n,"ccm(aes)"))return CRYPTO_ALGORITHM_AES_CCM;
	return CRYPTO_ALGORITHM_INVALID;
}

static crypto_algorithm alg_hmac_base(crypto_algorithm algorithm){
	switch(algorithm){
	case CRYPTO_ALGORITHM_HMAC_SHA1:return CRYPTO_ALGORITHM_SHA1;
	case CRYPTO_ALGORITHM_HMAC_SHA256:return CRYPTO_ALGORITHM_SHA256;
	case CRYPTO_ALGORITHM_HMAC_SHA384:return CRYPTO_ALGORITHM_SHA384;
	case CRYPTO_ALGORITHM_HMAC_SHA512:return CRYPTO_ALGORITHM_SHA512;
	default:return CRYPTO_ALGORITHM_INVALID;
	}
}

static bool alg_is_hash(const alg_state*a){
	return !strcmp(a->type,"hash");
}

static int alg_size_add(size_t left,size_t right,size_t*out){
	if(left>SIZE_MAX-right)return EOVERFLOW;
	*out=left+right;
	return 0;
}

static bool alg_fail_alloc(alg_state*a){
#ifdef CONFIG_SELFTEST
	if(!a->test_fail_alloc)return false;
	return --a->test_fail_alloc==0;
#else
	(void)a;
	return false;
#endif
}

/* Drops the key and every request state of the algorithm last bound. */
static void alg_reset(alg_state*a){
	crypto_hash_free(a->hash);
	if(a->key)crypto_memzero(a->key,a->key_len);
	free(a->key);
	if(a->input)crypto_memzero(a->input,a->input_len);
	free(a->input);
	if(a->output)crypto_memzero(a->output,a->output_len);
	free(a->output);
	a->hash=NULL;a->key=a->input=a->output=NULL;
	a->key_len=a->input_len=a->output_len=a->output_pos=a->iv_len=0;
	a->auth_size=a->assoc_len=0;
	a->op=a->pending_error=0;a->final=false;
	crypto_memzero(a->iv,sizeof(a->iv));
}

static int alg_release(socket*s){
	alg_state*a=s?s->private:NULL;
	if(!a)return 0;
	alg_reset(a);
	if(a->users&&!__atomic_sub_fetch(a->users,1,__ATOMIC_ACQ_REL))free(a->users);
	crypto_memzero(a,sizeof(*a));free(a);s->private=NULL;
	return 0;
}

static int alg_bind(socket*s,const socket_address*address){
	alg_state*a=s?s->private:NULL;const struct sockaddr_alg*sa;
	size_t type_len,name_len;
	char type[sizeof(a->type)],name[sizeof(a->name)];
	crypto_algorithm algorithm;
	int ret=0;
	if(!a||!address||address->length<sizeof(struct sockaddr_alg))return EINVAL;
	if((ret=mutex_lock_uninterruptible(&a->lock)))return ret;
	sa=(const void*)address->data;
	if(a->accepted){ret=EOPNOTSUPP;goto done;}
	if(sa->salg_family!=AF_ALG){ret=EAFNOSUPPORT;goto done;}
	type_len=strnlen((const char*)sa->salg_type,sizeof(sa->salg_type));
	name_len=strnlen((const char*)sa->salg_name,sizeof(sa->salg_name));
	if(type_len>=sizeof(type)||name_len>=sizeof(name)){ret=EINVAL;goto done;}
	memcpy(type,sa->salg_type,type_len);type[type_len]=0;
	memcpy(name,sa->salg_name,name_len);name[name_len]=0;
	if(!strcmp(type,"hash"))algorithm=alg_hash(name);
	else if(!strcmp(type,"skcipher")||!strcmp(type,"aead"))algorithm=alg_cipher(name);
	else{ret=EOPNOTSUPP;goto done;}
	if(algorithm==CRYPTO_ALGORITHM_INVALID){ret=ENOENT;goto done;}
	if(!strcmp(type,"aead")&&algorithm!=CRYPTO_ALGORITHM_AES_GCM&&
		algorithm!=CRYPTO_ALGORITHM_AES_CCM){ret=ENOENT;goto done;}
	if(!strcmp(type,"skcipher")&&(algorithm==CRYPTO_ALGORITHM_AES_GCM||
		algorithm==CRYPTO_ALGORITHM_AES_CCM||algorithm==CRYPTO_ALGORITHM_AES_CMAC)){ret=ENOENT;goto done;}
	/* As Linux does: not while an accepted socket uses it, else what was there goes. */
	if(__atomic_load_n(a->users,__ATOMIC_ACQUIRE)>1){ret=EBUSY;goto done;}
	alg_reset(a);
	memcpy(a->type,type,sizeof(a->type));
	memcpy(a->name,name,sizeof(a->name));
	a->algorithm=algorithm;
	spinlock_lock(&s->lock);
	s->state=SOCKET_CONNECTED;
	spinlock_unlock(&s->lock);
	done:
	mutex_unlock(&a->lock);
	return ret;
}

static int alg_setsockopt(socket*s,int level,int option,const socket_buffer*v){
	alg_state*a=s?s->private:NULL;uint8_t*key;uint32_t size;int ret=0;
	if(!a||level!=SOL_ALG)return ENOPROTOOPT;
	if((ret=mutex_lock_uninterruptible(&a->lock)))return ret;
	if(option==ALG_SET_KEY){
		if(!v||!v->length||v->length>ALG_MAX_INPUT){ret=EINVAL;goto done;}
		if(!(key=malloc(v->length))){ret=ENOMEM;goto done;}
		if(socket_buffer_read(v,0,key,v->length)){crypto_memzero(key,v->length);free(key);ret=EFAULT;goto done;}
		crypto_memzero(a->key,a->key_len);free(a->key);a->key=key;a->key_len=v->length;
		goto done;
	}
	if(option==ALG_SET_AEAD_AUTHSIZE){
		if(strcmp(a->type,"aead")||!v){ret=EINVAL;goto done;}
		size=v->length;
		if(size!=4&&size!=8&&size!=12&&size!=13&&size!=14&&size!=15&&size!=16){ret=EINVAL;goto done;}
		if(a->algorithm==CRYPTO_ALGORITHM_AES_CCM&&(size&1)){ret=EINVAL;goto done;}
		a->auth_size=size;
		goto done;
	}
#ifdef CONFIG_SELFTEST
	if(option==ALG_SET_TEST_FAIL_ALLOC){
		if(!v||v->length!=sizeof(size)){ret=EINVAL;goto done;}
		if(socket_buffer_read(v,0,&size,sizeof(size))){ret=EFAULT;goto done;}
		a->test_fail_alloc=size?:1;
		goto done;
	}
#endif
	if(!v||v->length!=sizeof(size)){ret=EINVAL;goto done;}
	if(socket_buffer_read(v,0,&size,sizeof(size))){ret=EFAULT;goto done;}
	if(option==ALG_SET_AEAD_ASSOCLEN){
		if(size>ALG_MAX_INPUT){ret=E2BIG;goto done;}
		a->assoc_len=size;goto done;
	}
	ret=EOPNOTSUPP;
	done:
	mutex_unlock(&a->lock);
	return ret;
}

static int alg_accept(socket*s,socket*c,int flags,socket_address*peer){
	alg_state*src=s?s->private:NULL,*dst=NULL;int ret=0;
	(void)flags;(void)peer;
	if(!src||!c)return EINVAL;
	if((ret=mutex_lock_uninterruptible(&src->lock)))return ret;
	spinlock_lock(&s->lock);
	if(s->state!=SOCKET_CONNECTED)ret=EINVAL;
	spinlock_unlock(&s->lock);
	if(ret)goto done;
	if(!(dst=zalloc(sizeof(*dst)))){ret=ENOMEM;goto done;}
	mutex_init(&dst->lock,"af-alg");
	memcpy(dst->type,src->type,sizeof(dst->type));
	memcpy(dst->name,src->name,sizeof(dst->name));
	dst->algorithm=src->algorithm;
	dst->auth_size=src->auth_size;
	dst->assoc_len=src->assoc_len;
	memcpy(dst->iv,src->iv,sizeof(dst->iv));
	dst->iv_len=src->iv_len;
	dst->op=src->op;
	c->private=dst;
	dst->accepted=true;
	dst->users=src->users;
	__atomic_add_fetch(dst->users,1,__ATOMIC_ACQ_REL);
	dst->key=NULL;dst->input=NULL;dst->output=NULL;dst->hash=NULL;
	dst->output_len=dst->output_pos=0;
	dst->key_len=dst->input_len=0;
	if(src->key_len){
		if(alg_fail_alloc(src)){ret=ENOMEM;goto fail;}
		if(!(dst->key=malloc(src->key_len))){ret=ENOMEM;goto fail;}
		memcpy(dst->key,src->key,src->key_len);
		dst->key_len=src->key_len;
	}
	if(!src->final&&src->input_len){
		if(alg_fail_alloc(src)){ret=ENOMEM;goto fail;}
		if(!(dst->input=malloc(src->input_len))){ret=ENOMEM;goto fail;}
		memcpy(dst->input,src->input,src->input_len);
		dst->input_len=src->input_len;
	}
	if(!src->final&&src->hash){
		if(alg_fail_alloc(src)){ret=ENOMEM;goto fail;}
		dst->hash=crypto_hash_clone(src->hash);
		if(!dst->hash){ret=ENOMEM;goto fail;}
	}
	goto done;
	fail:
	alg_release(c);
	done:
	mutex_unlock(&src->lock);
	return ret;
}

static int alg_cmsg(const socket_message*m,alg_state*a,alg_cmsg_state*next){
	_Alignas(struct cmsghdr) uint8_t control[256];size_t off=0;
	*next=(alg_cmsg_state){.op=a->op,.assoc_len=a->assoc_len,.iv_len=a->iv_len};
	memcpy(next->iv,a->iv,sizeof(next->iv));
	if(m->control_length>sizeof(control))return EMSGSIZE;
	if(socket_buffer_read(&m->control,0,control,m->control_length))return EFAULT;
	while(off+sizeof(struct cmsghdr)<=m->control_length){
		struct cmsghdr*h=(void*)(control+off);size_t remaining=m->control_length-off;
		size_t n;
		if(h->cmsg_len<sizeof(*h)||h->cmsg_len>remaining)return EINVAL;
		n=CMSG_ALIGN(h->cmsg_len);
		if(n>remaining)return EINVAL;
		if(h->cmsg_level==SOL_ALG&&h->cmsg_type==ALG_SET_OP){
			if(h->cmsg_len<CMSG_LEN(sizeof(uint32_t)))return EINVAL;
			memcpy(&next->op,CMSG_DATA(h),sizeof(uint32_t));
			if(next->op!=ALG_OP_ENCRYPT&&next->op!=ALG_OP_DECRYPT)return EINVAL;
		}else if(h->cmsg_level==SOL_ALG&&h->cmsg_type==ALG_SET_IV){
			struct af_alg_iv*iv;
			if(h->cmsg_len<CMSG_LEN(sizeof(uint32_t)))return EINVAL;
			iv=(void*)CMSG_DATA(h);
			if(iv->ivlen>sizeof(next->iv)||CMSG_LEN(sizeof(uint32_t)+iv->ivlen)>h->cmsg_len)return EINVAL;
			next->iv_len=iv->ivlen;memcpy(next->iv,iv->iv,iv->ivlen);
		}else if(h->cmsg_level==SOL_ALG&&h->cmsg_type==ALG_SET_AEAD_ASSOCLEN){
			if(strcmp(a->type,"aead")||h->cmsg_len!=CMSG_LEN(sizeof(uint32_t)))return EINVAL;
			memcpy(&next->assoc_len,CMSG_DATA(h),sizeof(next->assoc_len));
			if(next->assoc_len>ALG_MAX_INPUT)return E2BIG;
		}else return EINVAL;
		off+=n;
	}
	return 0;
}

static int alg_append(alg_state*a,const void*data,size_t length){
	uint8_t*grown;
	if(length>ALG_MAX_INPUT-a->input_len)return E2BIG;
	if(!length)return 0;
	if(!(grown=realloc(a->input,a->input_len+length)))return ENOMEM;
	a->input=grown;memcpy(a->input+a->input_len,data,length);a->input_len+=length;
	return 0;
}

// a request a signal ended is sent again, so what alg_append() added for it is not to stay
static void alg_unappend(alg_state*a,size_t length){
	if(!length)return;
	a->input_len-=length;
	crypto_memzero(a->input+a->input_len,length);
}

static int alg_hash_send(alg_state*a,const uint8_t*data,size_t length,bool more){
	int ret;crypto_algorithm base=alg_hmac_base(a->algorithm);
	if(a->final)return EINVAL;
	if(a->algorithm==CRYPTO_ALGORITHM_AES_CMAC){
		if((ret=alg_append(a,data,length)))return ret;
		if(more)return 0;
		if(!(a->output=malloc(16)))return ENOMEM;
		crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=a->key,.key_length=a->key_len,
			.src=a->input,.length=a->input_len,.digest=a->output,.digest_length=16};
		ret=crypto_submit(&r);
		if(ret==EINTR)alg_unappend(a,length);
		if(ret){crypto_memzero(a->output,16);free(a->output);a->output=NULL;return ret;}
		a->output_len=16;a->final=true;return 0;
	}
	if(a->algorithm>=CRYPTO_ALGORITHM_HMAC_SHA1&&a->algorithm<=CRYPTO_ALGORITHM_HMAC_SHA512){
		if(!a->key_len)return EINVAL;
		if((ret=alg_append(a,data,length)))return ret;
		if(more)return 0;
		if(!(a->output=malloc(crypto_hash_size(base))))return ENOMEM;
		crypto_request r={.algorithm=a->algorithm,.auth_key=a->key,.auth_key_length=a->key_len,
			.src=a->input,.length=a->input_len,.digest=a->output,.digest_length=crypto_hash_size(base)};
		ret=crypto_submit(&r);
		if(ret==EINTR)alg_unappend(a,length);
		if(ret){crypto_memzero(a->output,crypto_hash_size(base));free(a->output);a->output=NULL;return ret;}
		a->output_len=crypto_hash_size(base);a->final=true;
		return ret;
	}
	if(!a->hash&&!(a->hash=crypto_hash_create(a->algorithm)))return errno?:ENOMEM;
	if((ret=crypto_hash_update(a->hash,data,length)))return ret;
	if(more)return 0;
	if(!(a->output=malloc(crypto_hash_size(a->algorithm))))return ENOMEM;
	ret=crypto_hash_final(a->hash,a->output,crypto_hash_size(a->algorithm));
	if(ret){crypto_memzero(a->output,crypto_hash_size(a->algorithm));free(a->output);a->output=NULL;return ret;}
	a->output_len=crypto_hash_size(a->algorithm);a->final=true;
	return ret;
}

static int alg_kw_send(alg_state*a,const uint8_t*data,size_t length){
	uint8_t*work;size_t work_len,request_output_len;
	if(a->output)return EBUSY;
	if(length<16||length%8||a->iv_len!=8)return EINVAL;
	if(alg_size_add(length,8,&work_len))return EOVERFLOW;
	request_output_len=a->op==ALG_OP_ENCRYPT?work_len:length;
	if(!(work=malloc(work_len)))return ENOMEM;
	if(!(a->output=malloc(length))){free(work);return ENOMEM;}
	bool encrypt=a->op==ALG_OP_ENCRYPT;
	if(!encrypt){memcpy(work,a->iv,8);memcpy(work+8,data,length);}
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_KW,.encrypt=encrypt,.key=a->key,.key_length=a->key_len,
		.src=encrypt?data:work,.dst=encrypt?work:a->output,.length=encrypt?length:work_len,
		.output_length=request_output_len};
	int ret=crypto_submit(&r);
	if(!ret&&encrypt){memcpy(a->iv,work,8);memcpy(a->output,work+8,length);}
	crypto_memzero(work,work_len);free(work);
	if(ret){crypto_memzero(a->output,length);free(a->output);a->output=NULL;}
	else a->output_len=length;
	return ret;
}

static int alg_cipher_send(alg_state*a,const uint8_t*data,size_t length){
	crypto_request r={0};const uint8_t*input=data;size_t in_len=length,tag_len=a->auth_size?:16;
	size_t aad_len=0,output_len;
	bool aead=a->algorithm==CRYPTO_ALGORITHM_AES_GCM||a->algorithm==CRYPTO_ALGORITHM_AES_CCM;
	if(a->algorithm==CRYPTO_ALGORITHM_AES_KW)return alg_kw_send(a,data,length);
	if(a->output)return EBUSY;
	if(aead){
		if(a->assoc_len>length)return EINVAL;
		aad_len=a->assoc_len;
		if(a->op==ALG_OP_DECRYPT){
			if(tag_len>length||aad_len>length-tag_len)return EINVAL;
			r.tag=(uint8_t*)data+length-tag_len;in_len=length-tag_len;
		}
		r.associated_data=data;r.associated_data_length=aad_len;
		input=(uint8_t*)data+a->assoc_len;in_len-=a->assoc_len;
	}
	if(aead){
		if(alg_size_add(aad_len,in_len,&output_len))return EOVERFLOW;
		if(a->op==ALG_OP_ENCRYPT&&alg_size_add(output_len,tag_len,&output_len))return EOVERFLOW;
	}else output_len=in_len;
	if(alg_fail_alloc(a))return ENOMEM;
	if(!(a->output=malloc(output_len?:1)))return ENOMEM;
	a->output_len=output_len;
	if(aad_len)memcpy(a->output,data,aad_len);
	uint8_t tag[16];
	r=(crypto_request){.algorithm=a->algorithm,.encrypt=a->op==ALG_OP_ENCRYPT,.key=a->key,
		.key_length=a->key_len,.iv=a->iv_len?a->iv:NULL,.iv_length=a->iv_len,.src=input,.dst=a->output+aad_len,
		.length=in_len,.output_length=a->output_len,.associated_data=r.associated_data,
		.associated_data_length=r.associated_data_length,.tag=aad_len||!strcmp(a->type,"aead")?tag:NULL,
		.tag_length=!strcmp(a->type,"aead")?tag_len:0};
	if(a->op==ALG_OP_DECRYPT&&!strcmp(a->type,"aead"))r.tag=(uint8_t*)data+length-tag_len;
	int ret=crypto_submit(&r);
	if(!ret&&r.encrypt&&!strcmp(a->type,"aead"))
		memcpy(a->output+aad_len+in_len,tag,tag_len);
	if(ret){crypto_memzero(a->output,a->output_len);free(a->output);a->output=NULL;a->output_len=0;}
	crypto_memzero(tag,sizeof(tag));
	return ret;
}

static int alg_sendmsg(socket*s,socket_message*m,size_t*sent){
	alg_state*a=s?s->private:NULL;alg_cmsg_state cmsg;uint8_t*in=NULL;size_t n=m?m->length:0;int ret;
	if(!a||!m)return EINVAL;
	if((ret=mutex_lock_uninterruptible(&a->lock)))return ret;
	if((ret=alg_cmsg(m,a,&cmsg)))goto done;
	if(a->output&&!alg_is_hash(a)){ret=EINVAL;goto done;}
	if(a->pending_error){ret=EINVAL;goto done;}
	a->op=cmsg.op;a->assoc_len=cmsg.assoc_len;a->iv_len=cmsg.iv_len;
	memcpy(a->iv,cmsg.iv,sizeof(a->iv));
	if(!n&&!a->input_len&&!strcmp(a->type,"skcipher")){if(sent)*sent=0;goto done;}
	if(n>ALG_MAX_INPUT){ret=E2BIG;goto done;}
	if(n&&!(in=malloc(n))){ret=ENOMEM;goto done;}
	if(n&&socket_message_read(m,0,in,n)){crypto_memzero(in,n);free(in);ret=EFAULT;goto done;}
	if(alg_is_hash(a))ret=alg_hash_send(a,in,n,has_bit(m->flags,MSG_MORE));
	else if(has_bit(m->flags,MSG_MORE)){ret=alg_append(a,in,n);}
	else{
		ret=alg_append(a,in,n);
		if(!ret){
			ret=alg_cipher_send(a,a->input,a->input_len);
			if(ret==EINTR)alg_unappend(a,n);
			else if(ret!=EBUSY){
				if(ret&&!a->pending_error)a->pending_error=ret;
				ret=0;
			}
		}
		if(ret!=EBUSY&&ret!=EINTR){
			crypto_memzero(a->input,a->input_len);free(a->input);a->input=NULL;a->input_len=0;
		}
	}
	crypto_memzero(in,n);
	free(in);if(!ret&&sent)*sent=n;
	done:
	mutex_unlock(&a->lock);
	return ret;
}

static int alg_recvmsg(socket*s,socket_message*m,size_t*received){
	alg_state*a=s?s->private:NULL;size_t n;int ret=0;
	if(!a)return EAGAIN;
	if((ret=mutex_lock_uninterruptible(&a->lock)))return ret;
	if(a->pending_error){ret=a->pending_error;a->pending_error=0;goto done;}
	if(alg_is_hash(a)&&!a->final){
		int r=alg_hash_send(a,NULL,0,false);
		if(r){ret=r;goto done;}
	}
	if(!m||!a->output||a->output_pos>=a->output_len){ret=EAGAIN;goto done;}
	n=MIN(m->length,a->output_len-a->output_pos);
	if(socket_message_write(m,0,a->output+a->output_pos,n)){ret=EFAULT;goto done;}
	a->output_pos+=n;if(alg_is_hash(a)||a->output_pos==a->output_len){
		crypto_memzero(a->output,a->output_len);free(a->output);a->output=NULL;
		a->output_len=a->output_pos=0;
	}
	if(received)*received=n;
	done:
	mutex_unlock(&a->lock);
	return ret;
}

static const socket_operations alg_ops={.release=alg_release,.bind=alg_bind,.accept=alg_accept,
	.sendmsg=alg_sendmsg,.recvmsg=alg_recvmsg,.setsockopt=alg_setsockopt};
static int alg_create(socket*s,int protocol){
	alg_state*a;
	if(!s||s->type!=SOCK_SEQPACKET||protocol)return EPROTONOSUPPORT;
	if(!(a=zalloc(sizeof(*a))))return ENOMEM;
	if(!(a->users=malloc(sizeof(*a->users)))){free(a);return ENOMEM;}
	*a->users=1;
	mutex_init(&a->lock,"af-alg");
	s->private=a;s->ops=&alg_ops;return 0;
}
static socket_family alg_family={.family=AF_ALG,.create=alg_create};
REGISTER_SOCKET_FAMILY(alg_family);
