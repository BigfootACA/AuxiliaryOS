/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/mm/nodemask.h>
#include<kernel/task/cpumask.h>

#define DEFINE_MASK_API(_prefix,_type,_limit,_words) \
void _prefix##_zero(_type*mask){if(mask)memzero(mask,sizeof(*mask));} \
void _prefix##_fill(_type*mask){if(mask)memset(mask,0xff,sizeof(*mask));} \
bool _prefix##_empty(const _type*mask){ \
	if(!mask)return true; \
	for(size_t i=0;i<(_words);i++)if(mask->bits[i])return false; \
	return true; \
} \
void _prefix##_set(_type*mask,unsigned value){ \
	if(mask&&value<(_limit))mask->bits[value/64U]|=UINT64_C(1)<<(value%64U); \
} \
void _prefix##_clear(_type*mask,unsigned value){ \
	if(mask&&value<(_limit))mask->bits[value/64U]&=~(UINT64_C(1)<<(value%64U)); \
} \
bool _prefix##_test(const _type*mask,unsigned value){ \
	return mask&&value<(_limit)&&((mask->bits[value/64U]>>(value%64U))&1U); \
} \
void _prefix##_copy(_type*dst,const _type*src){ \
	if(dst&&src)memcpy(dst,src,sizeof(*dst)); \
} \
bool _prefix##_equal(const _type*left,const _type*right){ \
	return left&&right&&!memcmp(left,right,sizeof(*left)); \
} \
void _prefix##_and(_type*dst,const _type*left,const _type*right){ \
	if(!dst)return; \
	for(size_t i=0;i<(_words);i++)dst->bits[i]= \
		(left?left->bits[i]:0)&(right?right->bits[i]:0); \
} \
void _prefix##_or(_type*dst,const _type*left,const _type*right){ \
	if(!dst)return; \
	for(size_t i=0;i<(_words);i++)dst->bits[i]= \
		(left?left->bits[i]:0)|(right?right->bits[i]:0); \
} \
void _prefix##_andnot(_type*dst,const _type*left,const _type*right){ \
	if(!dst)return; \
	for(size_t i=0;i<(_words);i++)dst->bits[i]= \
		(left?left->bits[i]:0)&~(right?right->bits[i]:0); \
} \
unsigned _prefix##_weight(const _type*mask){ \
	unsigned total=0; \
	if(!mask)return 0; \
	for(size_t i=0;i<(_words);i++)total+=(unsigned)__builtin_popcountll(mask->bits[i]); \
	return total; \
} \
int _prefix##_first(const _type*mask){ \
	if(!mask)return -1; \
	for(size_t i=0;i<(_words);i++)if(mask->bits[i]){ \
		unsigned bit=(unsigned)__builtin_ctzll(mask->bits[i]); \
		unsigned value=(unsigned)i*64U+bit; \
		return value<(_limit)?(int)value:-1; \
	} \
	return -1; \
} \
int _prefix##_next(const _type*mask,unsigned value){ \
	if(!mask)return -1; \
	if(value+1U>=(_limit))return -1; \
	value++; \
	for(;value<(_limit);value++)if(_prefix##_test(mask,value))return (int)value; \
	return -1; \
}

DEFINE_MASK_API(nodemask,nodemask_t,NUMA_MAX_NODES,NODEMASK_WORDS)
DEFINE_MASK_API(cpumask,cpumask_t,CPUMASK_MAX_CPUS,CPUMASK_WORDS)

static bool parse_unsigned(const char**text,unsigned*value){
	uint64_t result=0;
	const char*cursor=*text;
	if(*cursor<'0'||*cursor>'9')return false;
	do{
		result=result*10U+(unsigned)(*cursor-'0');
		if(result>UINT32_MAX)return false;
		cursor++;
	}while(*cursor>='0'&&*cursor<='9');
	*text=cursor;
	*value=(unsigned)result;
	return true;
}

bool nodemask_parse_list(const char*text,nodemask_t*mask){
	unsigned first,last;
	if(!text||!mask)return false;
	nodemask_zero(mask);
	while(*text){
		if(!parse_unsigned(&text,&first)||first>=NUMA_MAX_NODES)return false;
		last=first;
		if(*text=='-'){
			text++;
			if(!parse_unsigned(&text,&last)||last>=NUMA_MAX_NODES||
				last<first)return false;
		}
		for(unsigned node=first;node<=last;node++)nodemask_set(mask,node);
		if(!*text)break;
		if(*text++!=',')return false;
		if(!*text)return false;
	}
	return true;
}

bool cpumask_parse_list(const char*text,cpumask_t*mask){
	unsigned first,last;
	if(!text||!mask)return false;
	cpumask_zero(mask);
	while(*text){
		if(!parse_unsigned(&text,&first)||first>=CPUMASK_MAX_CPUS)return false;
		last=first;
		if(*text=='-'){
			text++;
			if(!parse_unsigned(&text,&last)||last>=CPUMASK_MAX_CPUS||
				last<first)return false;
		}
		for(unsigned cpu=first;cpu<=last;cpu++)cpumask_set(mask,cpu);
		if(!*text)break;
		if(*text++!=',')return false;
		if(!*text)return false;
	}
	return true;
}

static size_t append_text(char*buffer,size_t size,size_t used,const char*text){
	size_t length=strlen(text);
	if(buffer&&size&&used<size){
		size_t copy=MIN(length,size-used-1U);
		memcpy(buffer+used,text,copy);
		buffer[used+copy]=0;
	}
	return used+length;
}

static size_t append_unsigned(char*buffer,size_t size,size_t used,unsigned value){
	char digits[16];
	size_t count=0;
	do{
		digits[count++]=(char)('0'+value%10U);
		value/=10U;
	}while(value);
	for(size_t i=0;i<count/2U;i++){
		char swap=digits[i];
		digits[i]=digits[count-i-1U];
		digits[count-i-1U]=swap;
	}
	digits[count]=0;
	return append_text(buffer,size,used,digits);
}

size_t nodemask_format_list(const nodemask_t*mask,char*buffer,size_t size){
	size_t used=0;
	int node=-1;
	if(buffer&&size)buffer[0]=0;
	if(!mask)return 0;
	while((node=nodemask_next(mask,(unsigned)node))>=0){
		int end=node;
		while(end+1<NUMA_MAX_NODES&&nodemask_test(mask,(unsigned)end+1))end++;
		if(used)used=append_text(buffer,size,used,",");
		used=append_unsigned(buffer,size,used,(unsigned)node);
		if(end!=node){
			used=append_text(buffer,size,used,"-");
			used=append_unsigned(buffer,size,used,(unsigned)end);
		}
		node=end;
	}
	return used;
}

size_t nodemask_format_hex(const nodemask_t*mask,char*buffer,size_t size){
	static const char hex[]="0123456789abcdef";
	unsigned groups=(NUMA_MAX_NODES+31U)/32U,high=0;
	size_t used=0;
	if(buffer&&size)buffer[0]=0;
	if(!mask)return 0;
	while(groups&&!((mask->bits[(groups-1U)/2U]>>(((groups-1U)&1U)*32U))&UINT32_MAX))groups--;
	if(!groups)return append_text(buffer,size,0,"0");
	for(unsigned group=groups;group--;){
		uint32_t value=(uint32_t)(mask->bits[group/2U]>>((group&1U)*32U));
		if(high++)used=append_text(buffer,size,used,",");
		bool started=false;
		for(int shift=28;shift>=0;shift-=4){
			unsigned digit=(value>>shift)&0xfU;
			if(!started&&!digit&&shift)continue;
			started=true;
			char one=hex[digit];
			if(buffer&&size&&used<size-1U)buffer[used]=one,buffer[used+1]=0;
			used++;
		}
	}
	return used;
}

size_t cpumask_format_list(const cpumask_t*mask,char*buffer,size_t size){
	size_t used=0;
	int cpu=-1;
	if(buffer&&size)buffer[0]=0;
	if(!mask)return 0;
	while((cpu=cpumask_next(mask,(unsigned)cpu))>=0){
		int end=cpu;
		while(end+1<(int)CPUMASK_MAX_CPUS&&cpumask_test(mask,(unsigned)end+1))end++;
		if(used)used=append_text(buffer,size,used,",");
		used=append_unsigned(buffer,size,used,(unsigned)cpu);
		if(end!=cpu){
			used=append_text(buffer,size,used,"-");
			used=append_unsigned(buffer,size,used,(unsigned)end);
		}
		cpu=end;
	}
	return used;
}

size_t cpumask_format_hex(const cpumask_t*mask,char*buffer,size_t size){
	static const char hex[]="0123456789abcdef";
	unsigned groups=(CPUMASK_MAX_CPUS+31U)/32U,high=0;
	size_t used=0;
	if(buffer&&size)buffer[0]=0;
	if(!mask)return 0;
	while(groups&&!((mask->bits[(groups-1U)/2U]>>(((groups-1U)&1U)*32U))&UINT32_MAX))groups--;
	if(!groups)return append_text(buffer,size,0,"0");
	for(unsigned group=groups;group--;){
		uint32_t value=(uint32_t)(mask->bits[group/2U]>>((group&1U)*32U));
		if(high++)used=append_text(buffer,size,used,",");
		bool started=false;
		for(int shift=28;shift>=0;shift-=4){
			unsigned digit=(value>>shift)&0xfU;
			if(!started&&!digit&&shift)continue;
			started=true;
			char one=hex[digit];
			if(buffer&&size&&used<size-1U)buffer[used]=one,buffer[used+1]=0;
			used++;
		}
	}
	return used;
}
