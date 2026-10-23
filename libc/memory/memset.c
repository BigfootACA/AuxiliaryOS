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

void*__memset_fallback(void*dest,int c,size_t n){
	value_collection v;
	value_collection_ptr d;
	if(unlikely(!dest))return NULL;
	d.ptr=dest;
	v.uint64=BITFILL64((uint64_t)c);
	while(n>0){
		#if defined(HAVE_uint64_t)
		if((d.n%p64)==0&&n>=4*p64){
			// a long aligned run: test the alignment once, not per element
			do{
				d.uint64[0]=v.uint64;
				d.uint64[1]=v.uint64;
				d.uint64[2]=v.uint64;
				d.uint64[3]=v.uint64;
				n-=4*p64,d.n+=4*p64;
			}while(n>=4*p64);
			continue;
		}
		if((d.n%p64)==0&&n>=p64){
			*d.uint64=v.uint64,n-=p64,d.n+=p64;
			continue;
		}
		#endif
		#if defined(HAVE_uint32_t)
		if((d.n%p32)==0&&n>=p32){
			*d.uint32=v.uint32,n-=p32,d.n+=p32;
			continue;
		}
		#endif
		#if defined(HAVE_uint16_t)
		if((d.n%p16)==0&&n>=p16){
			*d.uint16=v.uint16,n-=p16,d.n+=p16;
			continue;
		}
		#endif
		*d.uint8=v.uint8,n-=p8,d.n+=p8;
	}
	return dest;
}

void*__memset_unaligned(void*dest,int c,size_t n){
	value_collection v;
	value_collection_ptr d;
	if(unlikely(!dest))return NULL;
	d.ptr=dest;
	v.uint64=BITFILL64((uint64_t)c);
	while(n>0){
		#if defined(HAVE_uint64_t)
		if(n>=p64){
			*d.uint64=v.uint64,n-=p64,d.n+=p64;
			continue;
		}
		#endif
		#if defined(HAVE_uint32_t)
		if(n>=p32){
			*d.uint32=v.uint32,n-=p32,d.n+=p32;
			continue;
		}
		#endif
		#if defined(HAVE_uint16_t)
		if(n>=p16){
			*d.uint16=v.uint16,n-=p16,d.n+=p16;
			continue;
		}
		#endif
		*d.uint8=v.uint8,n-=p8,d.n+=p8;
	}
	return dest;
}

void*__memset_simple(void*dest,int c,size_t n){
	uint8_t*d=dest;
	if(unlikely(!dest))return NULL;
	for(;n;n--)*d++=c;
	return dest;
}
