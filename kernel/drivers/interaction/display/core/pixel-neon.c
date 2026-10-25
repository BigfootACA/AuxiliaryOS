/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>

typedef uint8_t bytes8 __attribute__((vector_size(8)));
typedef uint8_t bytes16 __attribute__((vector_size(16)));
typedef uint16_t words8 __attribute__((vector_size(16)));
typedef uint16_t halves8 __attribute__((vector_size(16)));
typedef uint32_t pixels4 __attribute__((vector_size(16)));

static words8 rounded(words8 n){
	n+=128;
	return (n+(n>>8))>>8;
}

static bytes8 blend(bytes8 s,bytes8 d,bytes8 a,uint8_t opacity){
	words8 alpha=rounded(__builtin_convertvector(a,words8)*opacity);
	words8 value=__builtin_convertvector(s,words8)*alpha+
		__builtin_convertvector(d,words8)*(255-alpha);
	return __builtin_convertvector(rounded(value),bytes8);
}

void pixel_blend32_neon(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity){
	bytes16 indices={0,0,0,0,4,4,4,4,8,8,8,8,12,12,12,12};
	bytes16 channels={0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3};
	bytes16 mask=(bytes16)(channels==(uint8_t)alpha_byte);
	uint8_t threshold=(127U+opacity)/((unsigned)opacity?:1U);
	indices+=(uint8_t)alpha_byte;
	for(size_t i=0;i<count;i+=4){
		bytes16 s,d,a,out;
		__builtin_memcpy(&s,(const uint8_t*)source+i*4,16);
		__builtin_memcpy(&d,(uint8_t*)dest+i*4,16);
		a=has_alpha?__builtin_shuffle(s,indices):(bytes16)(channels>=0);
		bytes8 low=blend(__builtin_shufflevector(s,s,0,1,2,3,4,5,6,7),
			__builtin_shufflevector(d,d,0,1,2,3,4,5,6,7),
			__builtin_shufflevector(a,a,0,1,2,3,4,5,6,7),opacity);
		bytes8 high=blend(__builtin_shufflevector(s,s,8,9,10,11,12,13,14,15),
			__builtin_shufflevector(d,d,8,9,10,11,12,13,14,15),
			__builtin_shufflevector(a,a,8,9,10,11,12,13,14,15),opacity);
		/* Effective alpha can round to zero even for a nonzero source alpha. */
		bytes16 zero=(bytes16)(a<threshold);
		if(!opacity)zero=(bytes16)(channels>=0);
		out=__builtin_shufflevector(low,high,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15)|mask;
		out=(out&~zero)|(d&zero);
		__builtin_memcpy((uint8_t*)dest+i*4,&out,16);
	}
}

void pixel_fill32_neon(void*dest,uint32_t pixel,size_t count){
	pixels4 fill={pixel,pixel,pixel,pixel};
	for(size_t i=0;i<count;i+=4)__builtin_memcpy((uint8_t*)dest+i*4,&fill,16);
}

void pixel_fill16_neon(void*dest,uint16_t pixel,size_t count){
	halves8 fill={pixel,pixel,pixel,pixel,pixel,pixel,pixel,pixel};
	for(size_t i=0;i<count;i+=8)__builtin_memcpy((uint8_t*)dest+i*2,&fill,16);
}

void pixel_copy_neon(void*dest,const void*source,size_t size){
	for(size_t i=0;i<size;i+=16){
		bytes16 data;
		__builtin_memcpy(&data,(const uint8_t*)source+i,16);
		__builtin_memcpy((uint8_t*)dest+i,&data,16);
	}
}

void pixel_scale32_neon(void*dest,const void*source,size_t width,size_t source_width){
	if(width==source_width*2){
		for(size_t x=0;x<width;x+=8){
			pixels4 v,lo,hi;
			__builtin_memcpy(&v,(const uint8_t*)source+x*2,16);
			lo=__builtin_shufflevector(v,v,0,0,1,1);
			hi=__builtin_shufflevector(v,v,2,2,3,3);
			__builtin_memcpy((uint8_t*)dest+x*4,&lo,16);
			__builtin_memcpy((uint8_t*)dest+x*4+16,&hi,16);
		}
	}else{
		for(size_t x=0;x<width;x+=4){
			pixels4 lo,hi,out;
			__builtin_memcpy(&lo,(const uint8_t*)source+x*8,16);
			__builtin_memcpy(&hi,(const uint8_t*)source+x*8+16,16);
			out=__builtin_shufflevector(lo,hi,0,2,4,6);
			__builtin_memcpy((uint8_t*)dest+x*4,&out,16);
		}
	}
}
