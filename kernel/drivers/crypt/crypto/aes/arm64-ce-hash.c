/* SPDX-License-Identifier: GPL-2.0-only */
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include<arm_neon.h>
#include<mbedtls/sha1.h>

/* FIPS 180-4; SHA1C/P/M perform four rounds and SHA1H rotates the old A. */
int ce_internal_sha1_process(mbedtls_sha1_context*ctx,const unsigned char data[64]){
	uint32x4_t abcd=vld1q_u32(ctx->state),saved=abcd,w[4];
	uint32_t e=ctx->state[4];
	for(unsigned i=0;i<4;i++)w[i]=vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data+i*16)));
	for(unsigned round=0;round<80;round+=4){
		unsigned i=(round/4)&3;
		if(round>=16)w[i]=vsha1su1q_u32(vsha1su0q_u32(w[i],w[(i+1)&3],w[(i+2)&3]),w[(i+3)&3]);
		uint32_t k=round<20?0x5a827999U:round<40?0x6ed9eba1U:round<60?0x8f1bbcdcU:0xca62c1d6U;
		uint32x4_t wk=vaddq_u32(w[i],vdupq_n_u32(k));
		uint32_t next_e=vsha1h_u32(vgetq_lane_u32(abcd,0));
		if(round<20)abcd=vsha1cq_u32(abcd,e,wk);
		else if(round<40||round>=60)abcd=vsha1pq_u32(abcd,e,wk);
		else abcd=vsha1mq_u32(abcd,e,wk);
		e=next_e;
	}
	vst1q_u32(ctx->state,vaddq_u32(abcd,saved));
	ctx->state[4]+=e;
	return 0;
}
