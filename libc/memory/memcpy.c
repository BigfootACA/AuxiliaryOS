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

void*__memcpy_fallback(void*dest,const void*src,size_t n){
	value_collection_ptr d,s;
	d.ptr=dest,s.ptr=(void*)src;
	if(unlikely(!dest||!src))return NULL;
	while(n>0){
		#if defined(HAVE_uint128_t)
		if((d.n%p128)==0&&(s.n%p128)==0&&n>=4*p128){
			// a long aligned run: test the alignment once, not per element
			do{
				d.uint128[0]=s.uint128[0];
				d.uint128[1]=s.uint128[1];
				d.uint128[2]=s.uint128[2];
				d.uint128[3]=s.uint128[3];
				n-=4*p128,d.n+=4*p128,s.n+=4*p128;
			}while(n>=4*p128);
			continue;
		}
		if((d.n%p128)==0&&(s.n%p128)==0&&n>=p128){
			*d.uint128=*s.uint128,n-=p128,d.n+=p128,s.n+=p128;
			continue;
		}
		#endif
		#if defined(HAVE_uint64_t)
		if((d.n%p64)==0&&(s.n%p64)==0&&n>=p64){
			#if defined(HAVE_uint128_t)
			if((d.n%p128)!=(s.n%p128))
			#endif
			while(n>=4*p64){
				d.uint64[0]=s.uint64[0];
				d.uint64[1]=s.uint64[1];
				d.uint64[2]=s.uint64[2];
				d.uint64[3]=s.uint64[3];
				n-=4*p64,d.n+=4*p64,s.n+=4*p64;
			}
			if(n<p64)continue;
			*d.uint64=*s.uint64,n-=p64,d.n+=p64,s.n+=p64;
			continue;
		}
		#endif
		#if defined(HAVE_uint32_t)
		if((d.n%p32)==0&&(s.n%p32)==0&&n>=p32){
			*d.uint32=*s.uint32,n-=p32,d.n+=p32,s.n+=p32;
			continue;
		}
		#endif
		#if defined(HAVE_uint16_t)
		if((d.n%p16)==0&&(s.n%p16)==0&&n>=p16){
			*d.uint16=*s.uint16,n-=p16,d.n+=p16,s.n+=p16;
			continue;
		}
		#endif
		*d.uint8=*s.uint8,n-=p8,d.n+=p8,s.n+=p8;
	}
	return dest;
}

void*__memcpy_unaligned(void*dest,const void*src,size_t n){
	value_collection_ptr d,s;
	d.ptr=dest,s.ptr=(void*)src;
	if(unlikely(!dest||!src))return NULL;
	while(n>0){
		#if defined(HAVE_uint128_t)
		if(n>=p128){
			*d.uint128=*s.uint128,n-=p128,d.n+=p128,s.n+=p128;
			continue;
		}
		#endif
		#if defined(HAVE_uint64_t)
		if(n>=p64){
			*d.uint64=*s.uint64,n-=p64,d.n+=p64,s.n+=p64;
			continue;
		}
		#endif
		#if defined(HAVE_uint32_t)
		if(n>=p32){
			*d.uint32=*s.uint32,n-=p32,d.n+=p32,s.n+=p32;
			continue;
		}
		#endif
		#if defined(HAVE_uint16_t)
		if(n>=p16){
			*d.uint16=*s.uint16,n-=p16,d.n+=p16,s.n+=p16;
			continue;
		}
		#endif
		*d.uint8=*s.uint8,n-=p8,d.n+=p8,s.n+=p8;
	}
	return dest;
}

void*__memcpy_simple(void*dest,const void*src,size_t n){
	uint8_t*d=dest;
	const uint8_t*s=src;
	if(unlikely(!dest||!src))return NULL;
	for(;n;n--)*d++=*s++;
	return dest;
}
