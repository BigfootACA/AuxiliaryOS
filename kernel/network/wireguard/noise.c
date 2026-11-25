// SPDX-License-Identifier: GPL-2.0-only
/* Noise IKpsk2 transcript adapted from Linux WireGuard (Jason A. Donenfeld). */
#include<monocypher.h>
#include<endian.h>
#include<string.h>
#include<kernel/crypt/blake2s.h>
#include"protocol.h"

static const uint8_t zero_key[32];
static const char construction[]="Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s";
static const char identifier[]="WireGuard v1 zx2c4 Jason@zx2c4.com";

static void hash_two(uint8_t out[32],const void*a,size_t alen,const void*b,size_t blen){
	struct blake2s_ctx ctx;
	blake2s_init(&ctx,32,NULL,0);
	blake2s_update(&ctx,a,alen);
	blake2s_update(&ctx,b,blen);
	blake2s_final(&ctx,out);
}

static void hmac(uint8_t out[32],const uint8_t key[32],const void*data,size_t length){
	uint8_t block[64],inner[32];
	for(size_t i=0;i<sizeof(block);i++)block[i]=0x36^(i<32?key[i]:0);
	hash_two(inner,block,sizeof(block),data,length);
	for(size_t i=0;i<sizeof(block);i++)block[i]^=0x36^0x5c;
	hash_two(out,block,sizeof(block),inner,sizeof(inner));
	explicit_bzero(inner,sizeof(inner));
	explicit_bzero(block,sizeof(block));
}

static void kdf(uint8_t a[32],uint8_t*b,uint8_t*c,const uint8_t chain[32],
	const void*data,size_t length){
	uint8_t secret[32],block[33];
	hmac(secret,chain,data,length);
	block[0]=1;
	hmac(block,secret,block,1);
	memcpy(a,block,32);
	if(b){
		block[32]=2;
		hmac(block,secret,block,sizeof(block));
		memcpy(b,block,32);
	}
	if(c){
		block[32]=3;
		hmac(c,secret,block,sizeof(block));
	}
	explicit_bzero(secret,sizeof(secret));
	explicit_bzero(block,sizeof(block));
}

void wg_mac(uint8_t out[16],const uint8_t key[32],const void*data,size_t length){
	struct blake2s_ctx ctx;
	blake2s_init(&ctx,16,key,32);
	blake2s_update(&ctx,data,length);
	blake2s_final(&ctx,out);
}

static void aead_init(crypto_aead_ctx*ctx,const uint8_t key[32],uint64_t counter){
	uint8_t nonce[12]={0};
	counter=htole64(counter);
	memcpy(nonce+4,&counter,sizeof(counter));
	crypto_aead_init_ietf(ctx,key,nonce);
}

void wg_aead_seal(uint8_t*out,const uint8_t*in,size_t length,const uint8_t key[32],
	uint64_t counter,const uint8_t*ad,size_t adlen){
	crypto_aead_ctx ctx;
	aead_init(&ctx,key,counter);
	crypto_aead_write(&ctx,out,out+length,ad,adlen,in,length);
	explicit_bzero(&ctx,sizeof(ctx));
}

bool wg_aead_open(uint8_t*out,const uint8_t*in,size_t length,const uint8_t key[32],
	uint64_t counter,const uint8_t*ad,size_t adlen){
	crypto_aead_ctx ctx;
	int r;
	if(length<WG_TAG_SIZE)return false;
	length-=WG_TAG_SIZE;
	aead_init(&ctx,key,counter);
	r=crypto_aead_read(&ctx,out,in+length,ad,adlen,in,length);
	explicit_bzero(&ctx,sizeof(ctx));
	return r==0;
}

bool wg_identity_init(struct wg_identity*id,const uint8_t secret[32],const uint8_t peer[32]){
	if(!crypto_verify32(secret,zero_key))return false;
	memcpy(id->secret,secret,32);
	memcpy(id->peer,peer,32);
	crypto_x25519_public_key(id->public,secret);
	crypto_x25519(id->shared,secret,peer);
	if(!crypto_verify32(id->public,peer)||!crypto_verify32(id->shared,zero_key)){
		explicit_bzero(id,sizeof(*id));
		return false;
	}
	hash_two(id->mac_in,"mac1----",8,id->public,32);
	hash_two(id->mac_out,"mac1----",8,id->peer,32);
	hash_two(id->cookie_key,"cookie--",8,id->peer,32);
	return true;
}

static void mix_hash(struct wg_noise*n,const void*data,size_t length){
	hash_two(n->hash,n->hash,32,data,length);
}

static void noise_init(struct wg_noise*n,const uint8_t responder[32]){
	hash_two(n->chain,construction,sizeof(construction)-1,NULL,0);
	hash_two(n->hash,n->chain,32,identifier,sizeof(identifier)-1);
	mix_hash(n,responder,32);
}

static void mix_ephemeral(struct wg_noise*n,const uint8_t ephemeral[32]){
	mix_hash(n,ephemeral,32);
	kdf(n->chain,NULL,NULL,n->chain,ephemeral,32);
}

static bool mix_dh(struct wg_noise*n,uint8_t*key,const uint8_t secret[32],const uint8_t public[32]){
	uint8_t shared[32];
	bool ok;
	crypto_x25519(shared,secret,public);
	ok=crypto_verify32(shared,zero_key)!=0;
	if(ok)kdf(n->chain,key,NULL,n->chain,shared,sizeof(shared));
	explicit_bzero(shared,sizeof(shared));
	return ok;
}

static void mix_psk(struct wg_noise*n,uint8_t key[32]){
	uint8_t temp[32];
	kdf(n->chain,temp,key,n->chain,zero_key,32);
	mix_hash(n,temp,32);
	explicit_bzero(temp,sizeof(temp));
}

static void seal(struct wg_noise*n,uint8_t*out,const uint8_t*in,size_t length,const uint8_t key[32]){
	wg_aead_seal(out,in,length,key,0,n->hash,32);
	mix_hash(n,out,length+WG_TAG_SIZE);
}

static bool unseal(struct wg_noise*n,uint8_t*out,const uint8_t*in,size_t length,const uint8_t key[32]){
	if(!wg_aead_open(out,in,length,key,0,n->hash,32))return false;
	mix_hash(n,in,length);
	return true;
}

bool wg_noise_initiate(const struct wg_identity*id,struct wg_init*msg,
	struct wg_noise*n,const uint8_t ephemeral[32],const uint8_t timestamp[12]){
	uint8_t key[32];
	bool ok;
	noise_init(n,id->peer);
	crypto_x25519_public_key(msg->ephemeral,ephemeral);
	mix_ephemeral(n,msg->ephemeral);
	if((ok=mix_dh(n,key,ephemeral,id->peer))){
		seal(n,msg->static_box,id->public,32,key);
		kdf(n->chain,key,NULL,n->chain,id->shared,32);
		seal(n,msg->timestamp_box,timestamp,12,key);
		wg_mac(msg->mac1,id->mac_out,msg,offsetof(struct wg_init,mac1));
	}
	explicit_bzero(key,sizeof(key));
	return ok;
}

bool wg_noise_reply(const struct wg_identity*id,const struct wg_init*msg,
	struct wg_response*out,const uint8_t ephemeral[32],uint8_t timestamp[12],struct wg_session*session){
	struct wg_noise n;
	uint8_t key[32],peer[32],stamp[12];
	bool ok=false;
	noise_init(&n,id->public);
	mix_ephemeral(&n,msg->ephemeral);
	if(!mix_dh(&n,key,id->secret,msg->ephemeral)||
	   !unseal(&n,peer,msg->static_box,sizeof(msg->static_box),key)||
	   crypto_verify32(peer,id->peer))goto done;
	kdf(n.chain,key,NULL,n.chain,id->shared,32);
	if(!unseal(&n,stamp,msg->timestamp_box,sizeof(msg->timestamp_box),key)||
	   memcmp(stamp,timestamp,12)<=0)goto done;
	crypto_x25519_public_key(out->ephemeral,ephemeral);
	mix_ephemeral(&n,out->ephemeral);
	if(!mix_dh(&n,NULL,ephemeral,msg->ephemeral)||!mix_dh(&n,NULL,ephemeral,peer))goto done;
	mix_psk(&n,key);
	seal(&n,out->empty_box,NULL,0,key);
	wg_mac(out->mac1,id->mac_out,out,offsetof(struct wg_response,mac1));
	kdf(session->rx,session->tx,NULL,n.chain,NULL,0);
	memcpy(timestamp,stamp,12);
	ok=true;
done:
	explicit_bzero(key,sizeof(key));
	explicit_bzero(stamp,sizeof(stamp));
	explicit_bzero(&n,sizeof(n));
	return ok;
}

bool wg_noise_finish(const struct wg_identity*id,const struct wg_handshake*hs,
	const struct wg_response*msg,struct wg_session*session){
	struct wg_noise n=hs->noise;
	uint8_t key[32],empty;
	bool ok=false;
	mix_ephemeral(&n,msg->ephemeral);
	if(!mix_dh(&n,NULL,hs->ephemeral,msg->ephemeral)||
	   !mix_dh(&n,NULL,id->secret,msg->ephemeral))goto done;
	mix_psk(&n,key);
	if(!unseal(&n,&empty,msg->empty_box,sizeof(msg->empty_box),key))goto done;
	kdf(session->tx,session->rx,NULL,n.chain,NULL,0);
	ok=true;
done:
	explicit_bzero(key,sizeof(key));
	explicit_bzero(&n,sizeof(n));
	return ok;
}

/* Set a replay bit only after authentication succeeds. */
bool wg_replay_accept(struct wg_session*key,uint64_t counter){
	uint64_t word=counter>>6,top=key->highest>>6;
	uint64_t*slot,mask;
	if(counter>=WG_REJECT_MESSAGES||
	   (counter<key->highest&&key->highest-counter>WG_COUNTER_WINDOW))return false;
	if(counter>key->highest){
		uint64_t next=top+1;
		if(word-top>=WG_COUNTER_WORDS)memset(key->used,0,sizeof(key->used));
		else for(;next<=word;next++)key->used[next%WG_COUNTER_WORDS]=0;
		key->highest=counter;
	}
	slot=&key->used[word%WG_COUNTER_WORDS];
	mask=UINT64_C(1)<<(counter%64);
	if(*slot&mask)return false;
	*slot|=mask;
	return true;
}
