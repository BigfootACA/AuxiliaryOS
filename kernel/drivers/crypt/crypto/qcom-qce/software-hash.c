/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qce-driver.h"

typedef struct qce_sha1_ctx{
	uint32_t state[5];
	uint64_t bytes;
	uint8_t block[QCE_SHA_BLOCK_SIZE];
	size_t used;
}qce_sha1_ctx;

typedef struct qce_sha256_ctx{
	uint32_t state[8];
	uint64_t bytes;
	uint8_t block[QCE_SHA_BLOCK_SIZE];
	size_t used;
}qce_sha256_ctx;

const uint32_t qce_sha1_initial[5]={
	UINT32_C(0x67452301),UINT32_C(0xefcdab89),UINT32_C(0x98badcfe),
	UINT32_C(0x10325476),UINT32_C(0xc3d2e1f0),
};

const uint32_t qce_sha256_initial[8]={
	UINT32_C(0x6a09e667),UINT32_C(0xbb67ae85),UINT32_C(0x3c6ef372),
	UINT32_C(0xa54ff53a),UINT32_C(0x510e527f),UINT32_C(0x9b05688c),
	UINT32_C(0x1f83d9ab),UINT32_C(0x5be0cd19),
};

static const uint32_t qce_sha256_k[64]={
	0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,
	0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
	0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,
	0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
	0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,
	0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
	0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,
	0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
	0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,
	0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
	0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,
	0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
	0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,
	0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
	0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,
	0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U,
};

uint32_t qce_load_be32(const uint8_t*data){
	return ((uint32_t)data[0]<<24)|((uint32_t)data[1]<<16)|
		((uint32_t)data[2]<<8)|data[3];
}

void qce_store_be32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)(value>>24),data[1]=(uint8_t)(value>>16);
	data[2]=(uint8_t)(value>>8),data[3]=(uint8_t)value;
}

static uint32_t qce_rol32(uint32_t value,unsigned shift){
	return (value<<shift)|(value>>(32U-shift));
}

static uint32_t qce_ror32(uint32_t value,unsigned shift){
	return (value>>shift)|(value<<(32U-shift));
}

static void qce_sha1_transform(qce_sha1_ctx*ctx,const uint8_t*block){
	uint32_t w[80],a,b,c,d,e;
	for(unsigned i=0;i<16;i++)w[i]=qce_load_be32(block+i*4U);
	for(unsigned i=16;i<80;i++)w[i]=qce_rol32(w[i-3U]^w[i-8U]^w[i-14U]^w[i-16U],1U);
	a=ctx->state[0],b=ctx->state[1],c=ctx->state[2];
	d=ctx->state[3],e=ctx->state[4];
	for(unsigned i=0;i<80;i++){
		uint32_t f,k,temp;
		if(i<20U)f=(b&c)|(~b&d),k=0x5a827999U;
		else if(i<40U)f=b^c^d,k=0x6ed9eba1U;
		else if(i<60U)f=(b&c)|(b&d)|(c&d),k=0x8f1bbcdcU;
		else f=b^c^d,k=0xca62c1d6U;
		temp=qce_rol32(a,5U)+f+e+k+w[i];
		e=d,d=c,c=qce_rol32(b,30U),b=a,a=temp;
	}
	ctx->state[0]+=a,ctx->state[1]+=b,ctx->state[2]+=c;
	ctx->state[3]+=d,ctx->state[4]+=e;
	memzero(w,sizeof(w));
}

static void qce_sha1_init(qce_sha1_ctx*ctx){
	memzero(ctx,sizeof(*ctx));
	memcpy(ctx->state,qce_sha1_initial,sizeof(qce_sha1_initial));
}

static void qce_sha1_update(qce_sha1_ctx*ctx,const void*buffer,size_t length){
	const uint8_t*data=buffer;
	ctx->bytes+=(uint64_t)length;
	while(length){
		size_t take=MIN(length,QCE_SHA_BLOCK_SIZE-ctx->used);
		memcpy(ctx->block+ctx->used,data,take);
		ctx->used+=take,data+=take,length-=take;
		if(ctx->used==QCE_SHA_BLOCK_SIZE){
			qce_sha1_transform(ctx,ctx->block),ctx->used=0;
		}
	}
}

static void qce_sha1_final(qce_sha1_ctx*ctx,uint8_t*out){
	uint64_t bits=ctx->bytes*8U;
	ctx->block[ctx->used++]=0x80U;
	if(ctx->used>56U){
		memzero(ctx->block+ctx->used,QCE_SHA_BLOCK_SIZE-ctx->used);
		qce_sha1_transform(ctx,ctx->block),ctx->used=0;
	}
	memzero(ctx->block+ctx->used,56U-ctx->used);
	for(unsigned i=0;i<8;i++)ctx->block[63U-i]=(uint8_t)(bits>>(i*8U));
	qce_sha1_transform(ctx,ctx->block);
	for(unsigned i=0;i<5;i++)qce_store_be32(out+i*4U,ctx->state[i]);
	memzero(ctx,sizeof(*ctx));
}

static void qce_sha256_transform(qce_sha256_ctx*ctx,const uint8_t*block){
	uint32_t w[64],a,b,c,d,e,f,g,h;
	for(unsigned i=0;i<16;i++)w[i]=qce_load_be32(block+i*4U);
	for(unsigned i=16;i<64;i++){
		uint32_t s0=qce_ror32(w[i-15U],7U)^qce_ror32(w[i-15U],18U)^
			(w[i-15U]>>3);
		uint32_t s1=qce_ror32(w[i-2U],17U)^qce_ror32(w[i-2U],19U)^
			(w[i-2U]>>10);
		w[i]=w[i-16U]+s0+w[i-7U]+s1;
	}
	a=ctx->state[0],b=ctx->state[1],c=ctx->state[2],d=ctx->state[3];
	e=ctx->state[4],f=ctx->state[5],g=ctx->state[6],h=ctx->state[7];
	for(unsigned i=0;i<64;i++){
		uint32_t s1=qce_ror32(e,6U)^qce_ror32(e,11U)^qce_ror32(e,25U);
		uint32_t choose=(e&f)^(~e&g);
		uint32_t t1=h+s1+choose+qce_sha256_k[i]+w[i];
		uint32_t s0=qce_ror32(a,2U)^qce_ror32(a,13U)^qce_ror32(a,22U);
		uint32_t majority=(a&b)^(a&c)^(b&c),t2=s0+majority;
		h=g,g=f,f=e,e=d+t1,d=c,c=b,b=a,a=t1+t2;
	}
	ctx->state[0]+=a,ctx->state[1]+=b,ctx->state[2]+=c;
	ctx->state[3]+=d,ctx->state[4]+=e,ctx->state[5]+=f;
	ctx->state[6]+=g,ctx->state[7]+=h;
	memzero(w,sizeof(w));
}

static void qce_sha256_init(qce_sha256_ctx*ctx){
	memzero(ctx,sizeof(*ctx));
	memcpy(ctx->state,qce_sha256_initial,sizeof(qce_sha256_initial));
}

static void qce_sha256_update(qce_sha256_ctx*ctx,const void*buffer,size_t length){
	const uint8_t*data=buffer;
	ctx->bytes+=(uint64_t)length;
	while(length){
		size_t take=MIN(length,QCE_SHA_BLOCK_SIZE-ctx->used);
		memcpy(ctx->block+ctx->used,data,take);
		ctx->used+=take,data+=take,length-=take;
		if(ctx->used==QCE_SHA_BLOCK_SIZE){
			qce_sha256_transform(ctx,ctx->block),ctx->used=0;
		}
	}
}

static void qce_sha256_final(qce_sha256_ctx*ctx,uint8_t*out){
	uint64_t bits=ctx->bytes*8U;
	ctx->block[ctx->used++]=0x80U;
	if(ctx->used>56U){
		memzero(ctx->block+ctx->used,QCE_SHA_BLOCK_SIZE-ctx->used);
		qce_sha256_transform(ctx,ctx->block),ctx->used=0;
	}
	memzero(ctx->block+ctx->used,56U-ctx->used);
	for(unsigned i=0;i<8;i++)ctx->block[63U-i]=(uint8_t)(bits>>(i*8U));
	qce_sha256_transform(ctx,ctx->block);
	for(unsigned i=0;i<8;i++)qce_store_be32(out+i*4U,ctx->state[i]);
	memzero(ctx,sizeof(*ctx));
}

void qce_software_hash(bool sha256,const void*data,size_t length,uint8_t*out){
	if(sha256){
		qce_sha256_ctx ctx;
		qce_sha256_init(&ctx),qce_sha256_update(&ctx,data,length);
		qce_sha256_final(&ctx,out);
	}else{
		qce_sha1_ctx ctx;
		qce_sha1_init(&ctx),qce_sha1_update(&ctx,data,length);
		qce_sha1_final(&ctx,out);
	}
}

void qce_software_hmac(bool sha256,const uint8_t*key,size_t key_length,const void*data,size_t length,uint8_t*out){
	uint8_t normalized[QCE_SHA_BLOCK_SIZE]={0},ipad[QCE_SHA_BLOCK_SIZE];
	uint8_t opad[QCE_SHA_BLOCK_SIZE],inner[CRYPTO_SHA256_DIGEST_SIZE];
	size_t digest_size=sha256?CRYPTO_SHA256_DIGEST_SIZE:CRYPTO_SHA1_DIGEST_SIZE;
	if(key_length>QCE_SHA_BLOCK_SIZE)
		qce_software_hash(sha256,key,key_length,normalized);
	else memcpy(normalized,key,key_length);
	for(unsigned i=0;i<QCE_SHA_BLOCK_SIZE;i++)
		ipad[i]=normalized[i]^0x36U,opad[i]=normalized[i]^0x5cU;
	if(sha256){
		qce_sha256_ctx ctx;
		qce_sha256_init(&ctx),qce_sha256_update(&ctx,ipad,sizeof(ipad));
		qce_sha256_update(&ctx,data,length),qce_sha256_final(&ctx,inner);
		qce_sha256_init(&ctx),qce_sha256_update(&ctx,opad,sizeof(opad));
		qce_sha256_update(&ctx,inner,digest_size),qce_sha256_final(&ctx,out);
	}else{
		qce_sha1_ctx ctx;
		qce_sha1_init(&ctx),qce_sha1_update(&ctx,ipad,sizeof(ipad));
		qce_sha1_update(&ctx,data,length),qce_sha1_final(&ctx,inner);
		qce_sha1_init(&ctx),qce_sha1_update(&ctx,opad,sizeof(opad));
		qce_sha1_update(&ctx,inner,digest_size),qce_sha1_final(&ctx,out);
	}
	memzero(normalized,sizeof(normalized)),memzero(ipad,sizeof(ipad));
	memzero(opad,sizeof(opad)),memzero(inner,sizeof(inner));
}
