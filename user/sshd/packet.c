/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<mbedtls/chacha20.h>
#include<mbedtls/poly1305.h>
#include<mbedtls/gcm.h>
#include<stdlib.h>
#include<string.h>

static void nonce(const sshcipher*k,uint8_t n[12]){
	memset(n,0,12);ssh_store32(n+8,k->seq);
}

static int crypt(sshcipher*k,uint8_t*p,size_t size,bool encrypt){
	uint8_t tag[16],iv[12],poly[32]={0};
	int r=-1;
	if(k->kind==1){
		nonce(k,iv);
		if(mbedtls_chacha20_crypt(k->key,iv,0,32,poly,poly))goto done;
		if(!encrypt){
			if(mbedtls_poly1305_mac(poly,p,size,tag))goto done;
			unsigned diff=0;
			for(unsigned i=0;i<16;i++)diff|=tag[i]^p[size+i];
			if(diff)goto done;
		}
		if(mbedtls_chacha20_crypt(k->key,iv,1,size-4,p+4,p+4))goto done;
		if(encrypt){
			if(mbedtls_chacha20_crypt(k->key+32,iv,0,4,p,p)||
				mbedtls_poly1305_mac(poly,p,size,p+size))goto done;
		}
		r=0;
	}else if(k->kind==2){
		unsigned left=0;
		for(unsigned i=4;i<12;i++)left|=k->iv[i]^255U;
		if(!left)goto done;
		mbedtls_gcm_context g;
		mbedtls_gcm_init(&g);
		r=mbedtls_gcm_setkey(&g,MBEDTLS_CIPHER_ID_AES,k->key,256);
		if(!r&&encrypt)r=mbedtls_gcm_crypt_and_tag(&g,MBEDTLS_GCM_ENCRYPT,size-4,
			k->iv,12,p,4,p+4,p+4,16,p+size);
		if(!r&&!encrypt)r=mbedtls_gcm_auth_decrypt(&g,size-4,k->iv,12,p,4,p+size,16,p+4,p+4);
		mbedtls_gcm_free(&g);
		if(!r)for(int i=11;i>=4;i--)if(++k->iv[i])break;
	}else r=0;
done:
	explicit_bzero(poly,sizeof(poly));explicit_bzero(tag,sizeof(tag));
	return r;
}

int ssh_send(sshconn*c,sshbuf*b){
	sshcipher*k=&c->out;
	sshbuf wire={0};
	unsigned block=k->kind==2?16:8;
	size_t pad=block-((b->len+1+(k->kind?0:4))%block);
	int r=-1;
	if(b->bad||!b->len||b->len>SSH_MAX-64||k->seq==UINT32_MAX)return -1;
	if(pad<4)pad+=block;
	ssh_u32(&wire,b->len+pad+1);ssh_u8(&wire,pad);ssh_put(&wire,b->d,b->len);
	uint8_t random[32];
	if(ssh_random(NULL,random,pad))goto done;
	ssh_put(&wire,random,pad);
	if(k->kind){uint8_t zero[16]={0};ssh_put(&wire,zero,16);}
	if(wire.bad||crypt(k,wire.d,wire.len-(k->kind?16:0),true))goto done;
	if(ssh_network(c,wire.d,wire.len,true))goto done;
	k->seq++;k->bytes+=wire.len;r=0;
done:
	ssh_free(&wire);return r;
}

int ssh_recv(sshconn*c,sshbuf*b){
	sshcipher*k=&c->in;
	uint8_t head[4],plain[4],iv[12];
	sshbuf wire={0};
	int r=-1;
	ssh_reset(b);
	if(k->seq==UINT32_MAX||ssh_network(c,head,4,false))goto done;
	memcpy(plain,head,4);
	if(k->kind==1){
		nonce(k,iv);
		if(mbedtls_chacha20_crypt(k->key+32,iv,0,4,head,plain))goto done;
	}
	uint32_t size=ssh_load32(plain);
	unsigned block=k->kind==2?16:8;
	if(size<6||size>SSH_MAX-32||(size+(k->kind?0:4))%block)goto done;
	ssh_put(&wire,head,4);
	size_t rest=size+(k->kind?16:0);
	uint8_t*zero=calloc(1,rest);
	if(!zero)goto done;
	ssh_put(&wire,zero,rest);free(zero);
	if(wire.bad||ssh_network(c,wire.d+4,rest,false)||crypt(k,wire.d,size+4,false))goto done;
	unsigned pad=wire.d[4];
	if(pad<4||pad+2>size)goto done;
	ssh_put(b,wire.d+5,size-pad-1);
	if(b->bad)goto done;
	c->received=k->seq++;k->bytes+=size+4;r=0;
done:
	ssh_free(&wire);return r;
}

int ssh_queue(sshconn*c,sshbuf*b){
	if(c->queued.pos){
		memmove(c->queued.d,c->queued.d+c->queued.pos,c->queued.len-c->queued.pos);
		c->queued.len-=c->queued.pos;c->queued.pos=0;
	}
	if(b->bad||!b->len||b->len>SSH_QUEUE_MAX-SSH_QUEUE_OVERHEAD||
		c->queued_count>=SSH_QUEUE_PACKETS||
		c->queued.len>SSH_QUEUE_MAX-SSH_QUEUE_OVERHEAD-b->len)return -1;
	c->queued.limit=SSH_QUEUE_MAX;
	ssh_u32(&c->queued,c->received);ssh_u32(&c->queued,c->epoch);
	ssh_string(&c->queued,b->d,b->len);
	if(c->queued.bad)return -1;
	c->queued_count++;return 0;
}

static bool known(unsigned type){
	return (type>=1&&type<=7)||type==20||type==21||type==30||type==31||
		(type>=50&&type<=53)||type==60||type==61||(type>=80&&type<=82)||(type>=90&&type<=100);
}

int ssh_next(sshconn*c,sshbuf*b){
	sshbuf*q=&c->queued;
	for(;;){
		uint32_t received;
		if(!q->len){if(ssh_recv(c,b))return -1;received=c->received;}
		else{
			sshbuf scan=ssh_view(q->d+q->pos,q->len-q->pos);
			received=ssh_get32(&scan);uint32_t epoch=ssh_get32(&scan);
			sshbuf packet=ssh_getstring(&scan);
			if(scan.bad||epoch>c->epoch||!c->queued_count)return -1;
			c->received=received;
			ssh_reset(b);ssh_put(b,packet.d,packet.len);
			q->pos+=scan.pos;
			c->queued_count--;
			if(q->pos==q->len){ssh_reset(q);c->queued_count=0;c->received=c->in.seq;}
			if(b->bad)return -1;
		}
		if(!b->len)return -1;
		unsigned type=b->d[0];
		if(type>=2&&type<=4)continue;
		if(known(type))return 0;
		sshbuf reply={0};ssh_u8(&reply,3);ssh_u32(&reply,received);
		int r=ssh_send(c,&reply);ssh_free(&reply);if(r)return -1;
	}
}
