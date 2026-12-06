/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<assert.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<errno.h>
#include"../kernel/security/seccomp/seccomp-private.h"

static uint32_t seed=0xa30c5471;
static uint32_t random_word(void){
	seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;
	return seed;
}

int main(void){
	struct seccomp_filter*f=calloc(1,sizeof(*f)+SECCOMP_MAX_INSNS*sizeof(*f->insns));
	struct seccomp_data data={.nr=123,.arch=0xc00000b7,.args={0x123456789abcdef0ULL}};
	const uint16_t codes[]={
		BPF_LD|BPF_W|BPF_ABS,BPF_ALU|BPF_AND|BPF_K,
		BPF_JMP|BPF_JA,BPF_JMP|BPF_JEQ|BPF_K,BPF_JMP|BPF_JGE|BPF_K,
		BPF_JMP|BPF_JGT|BPF_K,BPF_JMP|BPF_JSET|BPF_K,BPF_RET|BPF_K,
	};
	unsigned accepted=0;
	assert(f);
	f->len=SECCOMP_MAX_INSNS;
	for(unsigned i=0;i<f->len-1;i++)f->insns[i]=(struct sock_filter){BPF_JMP|BPF_JA,0,0,0};
	f->insns[f->len-1]=(struct sock_filter){BPF_RET|BPF_K,0,0,SECCOMP_RET_ERRNO|EACCES};
	assert(!seccomp_filter_validate(f->insns,f->len));
	assert(seccomp_filter_run(f,&data)==(SECCOMP_RET_ERRNO|EACCES));
	assert(seccomp_filter_validate(f->insns,SECCOMP_MAX_INSNS+1)==EINVAL);
	for(unsigned op=0;op<4;op++)for(unsigned direction=0;direction<2;direction++){
		f->len=4;
		f->insns[0]=(struct sock_filter){BPF_LD|BPF_W|BPF_ABS,0,0,0};
		f->insns[1]=(struct sock_filter){codes[op+3],0,1,direction?0xffffffffU:123};
		f->insns[2]=(struct sock_filter){BPF_RET|BPF_K,0,0,SECCOMP_RET_ERRNO|EACCES};
		f->insns[3]=(struct sock_filter){BPF_RET|BPF_K,0,0,SECCOMP_RET_ALLOW};
		assert(!seccomp_filter_validate(f->insns,f->len));
		uint32_t k=f->insns[1].k;
		bool take=op==0?data.nr==(int32_t)k:op==1?(uint32_t)data.nr>=k:
			op==2?(uint32_t)data.nr>k:((uint32_t)data.nr&k)!=0;
		assert(seccomp_filter_run(f,&data)==(take?(SECCOMP_RET_ERRNO|EACCES):SECCOMP_RET_ALLOW));
	}
	for(unsigned round=0;round<200000;round++){
		f->len=1+random_word()%64;
		for(unsigned pc=0;pc<f->len;pc++){
			struct sock_filter*i=&f->insns[pc];
			i->code=codes[random_word()%8];
			i->jt=random_word()%64;i->jf=random_word()%64;i->k=random_word();
			if(i->code==(BPF_LD|BPF_W|BPF_ABS))i->k=random_word()%80;
			if(i->code==(BPF_JMP|BPF_JA))i->k=round&1?random_word()%64:random_word();
			if(i->code==(BPF_RET|BPF_K))i->k=(round&1?SECCOMP_RET_ERRNO:SECCOMP_RET_ALLOW)|(random_word()&0xffff);
		}
		f->insns[f->len-1]=(struct sock_filter){BPF_RET|BPF_K,0,0,SECCOMP_RET_ALLOW};
		if(seccomp_filter_validate(f->insns,f->len))continue;
		accepted++;
		for(unsigned j=0;j<8;j++){
			data.nr=(int32_t)random_word();data.arch=random_word();
			uint32_t action=seccomp_filter_run(f,&data)&SECCOMP_RET_ACTION_FULL;
			assert(action==SECCOMP_RET_ERRNO||action==SECCOMP_RET_ALLOW);
		}
	}
	assert(accepted>1000);
	printf("seccomp filter: 200000 fuzz cases, %u valid programs, 8 branches and 4096-instruction boundary passed\n",accepted);
	free(f);
	return 0;
}
