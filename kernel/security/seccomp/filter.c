/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include"seccomp-private.h"

int seccomp_filter_validate(const struct sock_filter*code,unsigned len){
	if(!len||len>SECCOMP_MAX_INSNS)return EINVAL;
	if(code[len-1].code!=(BPF_RET|BPF_K))return EINVAL;
	for(unsigned pc=0;pc<len;pc++){
		const struct sock_filter*i=&code[pc];
		unsigned left=len-pc-1;
		switch(i->code){
			case BPF_LD|BPF_W|BPF_ABS:
				if((i->k&3)||i->k>sizeof(struct seccomp_data)-4)return EINVAL;
				break;
			case BPF_ALU|BPF_AND|BPF_K:break;
			case BPF_JMP|BPF_JA:
				if(i->k>=left)return EINVAL;
				break;
			case BPF_JMP|BPF_JEQ|BPF_K:
			case BPF_JMP|BPF_JGT|BPF_K:
			case BPF_JMP|BPF_JGE|BPF_K:
			case BPF_JMP|BPF_JSET|BPF_K:
				if(i->jt>=left||i->jf>=left)return EINVAL;
				break;
			case BPF_RET|BPF_K:
				if((i->k&SECCOMP_RET_ACTION_FULL)!=SECCOMP_RET_ALLOW&&
					(i->k&SECCOMP_RET_ACTION_FULL)!=SECCOMP_RET_ERRNO)return EINVAL;
				break;
			default:return EINVAL;
		}
	}
	return 0;
}

uint32_t seccomp_filter_run(const struct seccomp_filter*filter,const struct seccomp_data*data){
	uint32_t a=0;
	for(unsigned pc=0;pc<filter->len;pc++){
		const struct sock_filter*i=&filter->insns[pc];
		bool take;
		switch(i->code){
			case BPF_LD|BPF_W|BPF_ABS:memcpy(&a,(const char*)data+i->k,4);break;
			case BPF_ALU|BPF_AND|BPF_K:a&=i->k;break;
			case BPF_JMP|BPF_JA:pc+=i->k;break;
			case BPF_JMP|BPF_JEQ|BPF_K:take=a==i->k;goto jump;
			case BPF_JMP|BPF_JGT|BPF_K:take=a>i->k;goto jump;
			case BPF_JMP|BPF_JGE|BPF_K:take=a>=i->k;goto jump;
			case BPF_JMP|BPF_JSET|BPF_K:take=(a&i->k)!=0;
			jump:pc+=take?i->jt:i->jf;break;
			case BPF_RET|BPF_K:return i->k;
			default:return SECCOMP_RET_ERRNO|EPERM;
		}
	}
	return SECCOMP_RET_ERRNO|EPERM;
}
