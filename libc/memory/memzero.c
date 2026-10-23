#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<implement.h>
#include<value.h>

static const size_t p8=sizeof(uint8_t);
#if defined(HAVE_uint16_t)
static const size_t p16=sizeof(uint16_t);
#endif
#if defined(HAVE_uint32_t)
static const size_t p32=sizeof(uint32_t);
#endif
#if defined(HAVE_uint64_t)
static const size_t p64=sizeof(uint64_t);
#endif
#if defined(HAVE_uint128_t)
static const size_t p128=sizeof(uint128_t);
#endif

void*__memzero_fallback(void*dest,size_t n){
	value_collection_ptr d;
	if(unlikely(!dest))return NULL;
	d.ptr=dest;
	while(n>0){
		#if defined(HAVE_uint128_t)
		if((d.n%p128)==0&&n>=4*p128){
			// a long aligned run: test the alignment once, not per element
			do{
				d.uint128[0]=0;
				d.uint128[1]=0;
				d.uint128[2]=0;
				d.uint128[3]=0;
				n-=4*p128,d.n+=4*p128;
			}while(n>=4*p128);
			continue;
		}
		if((d.n%p128)==0&&n>=p128){
			*d.uint128=0,n-=p128,d.n+=p128;
			continue;
		}
		#endif
		#if defined(HAVE_uint64_t)
		if((d.n%p64)==0&&n>=p64){
			*d.uint64=0,n-=p64,d.n+=p64;
			continue;
		}
		#endif
		#if defined(HAVE_uint32_t)
		if((d.n%p32)==0&&n>=p32){
			*d.uint32=0,n-=p32,d.n+=p32;
			continue;
		}
		#endif
		#if defined(HAVE_uint16_t)
		if((d.n%p16)==0&&n>=p16){
			*d.uint16=0,n-=p16,d.n+=p16;
			continue;
		}
		#endif
		*d.uint8=0,n-=p8,d.n+=p8;
	}
	return dest;
}

void*__memzero_unaligned(void*dest,size_t n){
	value_collection_ptr d;
	if(unlikely(!dest))return NULL;
	d.ptr=dest;
	while(n>0){
		#if defined(HAVE_uint128_t)
		if(n>=p128){
			*d.uint128=0,n-=p128,d.n+=p128;
			continue;
		}
		#endif
		#if defined(HAVE_uint64_t)
		if(n>=p64){
			*d.uint64=0,n-=p64,d.n+=p64;
			continue;
		}
		#endif
		#if defined(HAVE_uint32_t)
		if(n>=p32){
			*d.uint32=0,n-=p32,d.n+=p32;
			continue;
		}
		#endif
		#if defined(HAVE_uint16_t)
		if(n>=p16){
			*d.uint16=0,n-=p16,d.n+=p16;
			continue;
		}
		#endif
		*d.uint8=0,n-=p8,d.n+=p8;
	}
	return dest;
}

void*__memzero_simple(void*dest,size_t n){
	uint8_t*d=dest;
	if(unlikely(!dest))return NULL;
	for(;n;n--)*d++=0;
	return dest;
}

void*__memzero_use_memset(void*dest,size_t n){
	return memset(dest,0,n);
}
