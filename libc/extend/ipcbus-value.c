/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS values: checking, reading in place, writing, and trees
 *
 * Shared by the kernel, which checks every message a process sends, and
 * by programs, which build and read them. See include/stdc/ipcbus-value.h
 * for the encoding.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>

#define TAG(type,flags) ((uint32_t)(type)|((uint32_t)(flags)<<8))
#define TAG_TYPE(tag) ((tag)&0xFFU)
#define TAG_FLAGS(tag) (((tag)>>8)&0xFFU)

static inline uint64_t round8(uint64_t n){
	return (n+7)&~(uint64_t)7;
}

// every field sits on its natural boundary, so these are single loads
static inline uint32_t ld32(const uint8_t*p){
	uint32_t v;
	memcpy(&v,__builtin_assume_aligned(p,4),sizeof(v));
	return v;
}

static inline uint64_t ld64(const uint8_t*p){
	uint64_t v;
	memcpy(&v,__builtin_assume_aligned(p,8),sizeof(v));
	return v;
}

static inline void st32(uint8_t*p,uint32_t v){
	memcpy(__builtin_assume_aligned(p,4),&v,sizeof(v));
}

static inline void st64(uint8_t*p,uint64_t v){
	memcpy(__builtin_assume_aligned(p,8),&v,sizeof(v));
}

// a key takes its length, its bytes and a NUL, rounded to 8
static inline uint64_t key_size(uint64_t len){
	return round8(4+len+1);
}

static bool utf8_valid(const uint8_t*s,size_t len){
	size_t i=0;
	while(i<len){
		// runs of ASCII a word at a time
		if(!((uintptr_t)(s+i)&7))while(len-i>=8&&!(ld64(s+i)&UINT64_C(0x8080808080808080)))i+=8;
		if(i>=len)break;
		uint8_t c=s[i];
		uint32_t cp;
		size_t n;
		if(c<0x80){
			i++;
			continue;
		}
		if(c>=0xC2&&c<=0xDF)n=1,cp=c&0x1FU;
		else if(c>=0xE0&&c<=0xEF)n=2,cp=c&0x0FU;
		else if(c>=0xF0&&c<=0xF4)n=3,cp=c&0x07U;
		else return false;
		if(len-i-1<n)return false;
		for(size_t k=1;k<=n;k++){
			uint8_t d=s[i+k];
			if((d&0xC0)!=0x80)return false;
			cp=(cp<<6)|(d&0x3FU);
		}
		// no overlong forms, surrogates or code points past U+10FFFF
		if(n==2&&(cp<0x800||(cp>=0xD800&&cp<=0xDFFF)))return false;
		if(n==3&&(cp<0x10000||cp>0x10FFFF))return false;
		i+=n+1;
	}
	return true;
}

static int key_cmp(const uint8_t*a,size_t alen,const uint8_t*b,size_t blen){
	int r=memcmp(a,b,alen<blen?alen:blen);
	if(r)return r;
	return alen<blen?-1:alen>blen;
}

// the size of a value already known to be well formed
static uint32_t value_size(const uint8_t*p){
	uint32_t tag=ld32(p),arg=ld32(p+4);
	switch(TAG_TYPE(tag)){
		case IPCBUS_TYPE_INTEGER:return TAG_FLAGS(tag)&IPCBUS_VALUE_SMALL?8:16;
		case IPCBUS_TYPE_NUMBER:return 16;
		case IPCBUS_TYPE_STRING:return (uint32_t)(8+round8((uint64_t)arg+1));
		case IPCBUS_TYPE_BLOB:return (uint32_t)(8+round8(arg));
		case IPCBUS_TYPE_SHM:return 24;
		case IPCBUS_TYPE_ARRAY:
		case IPCBUS_TYPE_MAP:return ld32(p+8);
		default:return 8;
	}
}

/* ------------------------------------------------------------- checking */

typedef struct check_frame{
	uint32_t start;
	uint32_t index_off;
	uint32_t count;
	uint32_t i;
	uint32_t next;
	uint8_t type;
}check_frame;

static int claim_fd(ipcbus_value_check_info*info,uint32_t index){
	uint32_t bit;
	if(!info||index>=info->nfds||index>=IPCBUS_MAX_FDS)return EINVAL;
	bit=UINT32_C(1)<<index;
	if(info->used&bit)return EINVAL;
	info->used|=bit;
	return 0;
}

/*
 * One value at q, ending by limit. A container's own header is checked
 * here and its contents later, through the frame it fills in.
 */
static int check_one(const uint8_t*b,uint32_t q,uint32_t limit,ipcbus_value_check_info*info,uint32_t*size,check_frame*frame,bool*container){
	uint32_t tag,arg,type,flags;
	uint64_t need=8;
	*container=false;
	if(limit-q<8)return EINVAL;
	tag=ld32(b+q);
	arg=ld32(b+q+4);
	type=TAG_TYPE(tag);
	flags=TAG_FLAGS(tag);
	if(tag>>16)return EINVAL;
	switch(type){
		case IPCBUS_TYPE_NULL:
			if(flags||arg)return EINVAL;
		break;
		case IPCBUS_TYPE_BOOL:
			if(flags||arg>1)return EINVAL;
		break;
		case IPCBUS_TYPE_INTEGER:
			if(flags==IPCBUS_VALUE_SMALL)break;
			if(flags||arg)return EINVAL;
			need=16;
		break;
		case IPCBUS_TYPE_NUMBER:
			if(flags||arg)return EINVAL;
			need=16;
		break;
		case IPCBUS_TYPE_STRING:
			if(flags)return EINVAL;
			need=8+round8((uint64_t)arg+1);
			// NUL ended as well as counted, and no NUL within: read either way it is the same string
			if(need>limit-q||b[q+8+arg]||memchr(b+q+8,0,arg)||!utf8_valid(b+q+8,arg))return EINVAL;
		break;
		case IPCBUS_TYPE_BLOB:
			if(flags)return EINVAL;
			need=8+round8(arg);
		break;
		case IPCBUS_TYPE_FD:
			if(flags||claim_fd(info,arg))return EINVAL;
		break;
		case IPCBUS_TYPE_SHM:{
			uint64_t offset,length;
			need=24;
			if(flags&~IPCBUS_VALUE_WRITE||need>limit-q)return EINVAL;
			offset=ld64(b+q+8);
			length=ld64(b+q+16);
			if(!length||offset+length<offset||claim_fd(info,arg))return EINVAL;
			info->shm|=UINT32_C(1)<<arg;
			if(flags&IPCBUS_VALUE_WRITE)info->shm_write|=UINT32_C(1)<<arg;
			info->shm_at[arg]=q;
		}break;
		case IPCBUS_TYPE_ARRAY:
		case IPCBUS_TYPE_MAP:{
			uint32_t csize,index_off;
			uint64_t index_bytes=(uint64_t)arg*(type==IPCBUS_TYPE_MAP?8:4);
			if(flags||limit-q<16)return EINVAL;
			csize=ld32(b+q+8);
			index_off=ld32(b+q+12);
			if(csize>limit-q||(csize&7)||(index_off&7)||index_off<16||index_off>csize)return EINVAL;
			if((uint64_t)index_off+round8(index_bytes)!=csize)return EINVAL;
			*frame=(check_frame){.start=q,.index_off=index_off,.count=arg,.next=q+16,.type=(uint8_t)type};
			*container=true;
			*size=csize;
		}return 0;
		default:return EINVAL;
	}
	if(need>limit-q)return EINVAL;
	*size=(uint32_t)need;
	return 0;
}

static int check_key(const uint8_t*b,uint32_t q,uint32_t limit,uint32_t*size){
	uint32_t len;
	uint64_t need;
	if(limit-q<8)return EINVAL;
	len=ld32(b+q);
	need=key_size(len);
	if(need>limit-q||b[q+4+len]||memchr(b+q+4,0,len)||!utf8_valid(b+q+4,len))return EINVAL;
	*size=(uint32_t)need;
	return 0;
}

// a map's order table names every entry once, in strictly rising key order
static int check_order(const uint8_t*b,const check_frame*f){
	const uint8_t*offs=b+f->start+f->index_off,*order=offs+4*(size_t)f->count;
	const uint8_t*prev=NULL;
	uint32_t prev_len=0;
	for(uint32_t k=0;k<f->count;k++){
		uint32_t o=ld32(order+4*(size_t)k);
		const uint8_t*key;
		if(o>=f->count)return EINVAL;
		key=b+f->start+ld32(offs+4*(size_t)o);
		if(prev&&key_cmp(prev,prev_len,key+4,ld32(key))>=0)return EINVAL;
		prev=key+4;
		prev_len=ld32(key);
	}
	return 0;
}

int ipcbus_value_check(const void*data,size_t len,ipcbus_value_check_info*info){
	check_frame st[IPCBUS_VALUE_DEPTH],frame;
	const uint8_t*b=data;
	uint32_t size,nfds=info?info->nfds:0;
	unsigned depth=0;
	bool container;
	int r;
	if(info)info->used=info->shm=info->shm_write=0;
	if(nfds>IPCBUS_MAX_FDS)return EINVAL;
	// an empty message is NULL, which names no descriptor
	if(!len)return nfds?EINVAL:0;
	if(((uintptr_t)b&7)||(len&7)||len>UINT32_MAX)return EINVAL;
	if((r=check_one(b,0,(uint32_t)len,info,&size,&frame,&container)))return r;
	if(size!=len)return EINVAL;
	if(container)st[depth++]=frame;
	while(depth){
		check_frame*f=&st[depth-1];
		uint32_t q=f->next,limit=f->start+f->index_off,key=0;
		if(f->i==f->count){
			// the children fill the space up to the index exactly
			if(f->next!=limit)return EINVAL;
			if(f->type==IPCBUS_TYPE_MAP&&(r=check_order(b,f)))return r;
			depth--;
			continue;
		}
		if(ld32(b+limit+4*(size_t)f->i)!=q-f->start)return EINVAL;
		if(f->type==IPCBUS_TYPE_MAP&&(r=check_key(b,q,limit,&key)))return r;
		q+=key;
		if((r=check_one(b,q,limit,info,&size,&frame,&container)))return r;
		f->next=q+size;
		f->i++;
		if(container){
			if(depth==IPCBUS_VALUE_DEPTH)return EINVAL;
			st[depth++]=frame;
		}
	}
	// every descriptor sent is named
	if(nfds&&info->used!=(UINT32_MAX>>(32-nfds)))return EINVAL;
	return 0;
}

/* ---------------------------------------------------------------- views */

static const uint64_t null_value=IPCBUS_TYPE_NULL;

ipcbus_view ipcbus_view_root(const void*data,size_t len,ipcbus_fdset*fds){
	return (ipcbus_view){.at=len?data:(const uint8_t*)&null_value,.fds=fds};
}

ipcbus_type ipcbus_view_type(ipcbus_view v){
	return v.at?(ipcbus_type)TAG_TYPE(ld32(v.at)):IPCBUS_TYPE_INVALID;
}

size_t ipcbus_view_size(ipcbus_view v){
	return v.at?value_size(v.at):0;
}

bool ipcbus_view_is_null(ipcbus_view v){
	return ipcbus_view_type(v)==IPCBUS_TYPE_NULL;
}

bool ipcbus_view_bool(ipcbus_view v,bool*out){
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_BOOL)return false;
	*out=ld32(v.at+4)!=0;
	return true;
}

bool ipcbus_view_int(ipcbus_view v,int64_t*out){
	uint32_t tag;
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_INTEGER)return false;
	tag=ld32(v.at);
	*out=TAG_FLAGS(tag)&IPCBUS_VALUE_SMALL?(int64_t)(int32_t)ld32(v.at+4):(int64_t)ld64(v.at+8);
	return true;
}

bool ipcbus_view_number(ipcbus_view v,double*out){
	int64_t i;
	if(ipcbus_view_int(v,&i)){
		*out=(double)i;
		return true;
	}
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_NUMBER)return false;
	memcpy(out,v.at+8,sizeof(*out));
	return true;
}

const char*ipcbus_view_string(ipcbus_view v,size_t*len){
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_STRING)return NULL;
	if(len)*len=ld32(v.at+4);
	return (const char*)v.at+8;
}

const void*ipcbus_view_blob(ipcbus_view v,size_t*len){
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_BLOB)return NULL;
	if(len)*len=ld32(v.at+4);
	return v.at+8;
}

size_t ipcbus_view_count(ipcbus_view v){
	ipcbus_type type=ipcbus_view_type(v);
	return type==IPCBUS_TYPE_ARRAY||type==IPCBUS_TYPE_MAP?ld32(v.at+4):0;
}

// where entry i starts: an array element, or a map entry's key
static const uint8_t*child(ipcbus_view v,size_t i){
	return v.at+ld32(v.at+ld32(v.at+12)+4*i);
}

ipcbus_view ipcbus_view_at(ipcbus_view v,size_t i){
	const uint8_t*at;
	if(i>=ipcbus_view_count(v))return (ipcbus_view){0};
	at=child(v,i);
	if(TAG_TYPE(ld32(v.at))==IPCBUS_TYPE_MAP)at+=key_size(ld32(at));
	return (ipcbus_view){.at=at,.fds=v.fds};
}

const char*ipcbus_view_key_at(ipcbus_view v,size_t i,size_t*len){
	const uint8_t*key;
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_MAP||i>=ld32(v.at+4))return NULL;
	key=child(v,i);
	if(len)*len=ld32(key);
	return (const char*)key+4;
}

ipcbus_view ipcbus_view_getn(ipcbus_view v,const char*key,size_t len){
	const uint8_t*offs,*order;
	size_t lo=0,hi;
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_MAP||!key)return (ipcbus_view){0};
	hi=ld32(v.at+4);
	offs=v.at+ld32(v.at+12);
	order=offs+4*hi;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		const uint8_t*at=v.at+ld32(offs+4*(size_t)ld32(order+4*mid));
		int r=key_cmp((const uint8_t*)key,len,at+4,ld32(at));
		if(!r)return (ipcbus_view){.at=at+key_size(ld32(at)),.fds=v.fds};
		if(r<0)hi=mid;
		else lo=mid+1;
	}
	return (ipcbus_view){0};
}

ipcbus_view ipcbus_view_get(ipcbus_view v,const char*key){
	return key?ipcbus_view_getn(v,key,strlen(key)):(ipcbus_view){0};
}

// the slot an FD or SHM value names, if the reader still has it
static int fd_slot(ipcbus_view v,ipcbus_type type){
	uint32_t index;
	if(ipcbus_view_type(v)!=type||!v.fds)return -1;
	index=ld32(v.at+4);
	if(index>=v.fds->count||index>=32||(v.fds->taken&(UINT32_C(1)<<index)))return -1;
	return (int)index;
}

int ipcbus_view_fd(ipcbus_view v){
	int slot=fd_slot(v,IPCBUS_TYPE_FD);
	return slot<0?-1:v.fds->fds[slot];
}

int ipcbus_view_take_fd(ipcbus_view v){
	int slot=fd_slot(v,IPCBUS_TYPE_FD);
	if(slot<0)return -1;
	v.fds->taken|=UINT32_C(1)<<slot;
	return v.fds->fds[slot];
}

bool ipcbus_view_shm(ipcbus_view v,ipcbus_shm_ref*out){
	int slot=fd_slot(v,IPCBUS_TYPE_SHM);
	if(slot<0)return false;
	out->fd=v.fds->fds[slot];
	out->offset=ld64(v.at+8);
	out->size=ld64(v.at+16);
	out->writable=TAG_FLAGS(ld32(v.at))&IPCBUS_VALUE_WRITE;
	return true;
}

int ipcbus_view_take_shm(ipcbus_view v,ipcbus_shm_ref*out){
	if(!ipcbus_view_shm(v,out))return -1;
	v.fds->taken|=UINT32_C(1)<<ld32(v.at+4);
	return out->fd;
}

/* -------------------------------------------------------------- writers */

__attribute__((weak)) void*ipcbus_buffer_alloc(size_t size){return malloc(size);}
__attribute__((weak)) void ipcbus_buffer_free(void*buffer){free(buffer);}

void ipcbus_writer_init(ipcbus_writer*w,void*buf,size_t cap){
	w->buf=buf;
	w->cap=buf?cap:0;
	w->grows=!buf;
	w->offs=w->inline_offs;
	w->offs_cap=IPCBUS_WRITER_INLINE_OFFSETS;
	ipcbus_writer_reset(w);
	if((uintptr_t)buf&7)w->error=EINVAL;
}

void ipcbus_writer_reset(ipcbus_writer*w){
	w->len=0;
	w->root=false;
	w->error=0;
	w->depth=0;
	w->noffs=0;
	w->nfds=0;
}

void ipcbus_writer_fini(ipcbus_writer*w){
	if(w->grows)ipcbus_buffer_free(w->buf);
	if(w->offs!=w->inline_offs)ipcbus_buffer_free(w->offs);
	w->buf=NULL;
	w->offs=w->inline_offs;
	w->cap=0;
}

static int fail(ipcbus_writer*w,int error){
	if(!w->error)w->error=error;
	return w->error;
}

// n bytes at the end, as an offset: the buffer may move while it grows
static int reserve(ipcbus_writer*w,size_t n,size_t*at){
	if(w->error)return w->error;
	if(n>UINT32_MAX-w->len)return fail(w,E2BIG);
	if(n>w->cap-w->len){
		size_t want=w->cap?w->cap:256;
		uint8_t*grown;
		if(!w->grows)return fail(w,ENOBUFS);
		while(want-w->len<n)want*=2;
		if(!(grown=ipcbus_buffer_alloc(want)))return fail(w,ENOMEM);
		if(w->len)memcpy(grown,w->buf,w->len);
		ipcbus_buffer_free(w->buf);
		w->buf=grown;
		w->cap=want;
	}
	*at=w->len;
	w->len+=n;
	return 0;
}

static int push_off(ipcbus_writer*w,uint32_t off){
	if(w->noffs==w->offs_cap){
		size_t want=w->offs_cap*2;
		uint32_t*grown;
		if(!(grown=ipcbus_buffer_alloc(want*sizeof(*grown))))return fail(w,ENOMEM);
		memcpy(grown,w->offs,w->noffs*sizeof(*grown));
		if(w->offs!=w->inline_offs)ipcbus_buffer_free(w->offs);
		w->offs=grown;
		w->offs_cap=want;
	}
	w->offs[w->noffs++]=off;
	return 0;
}

// where the next value may go: the root once, an array element, or after a key
static int before_value(ipcbus_writer*w){
	ipcbus_writer_frame*f;
	if(w->error)return w->error;
	if(!w->depth){
		if(w->root)return fail(w,EINVAL);
		w->root=true;
		return 0;
	}
	f=&w->open[w->depth-1];
	if(f->type==IPCBUS_TYPE_ARRAY)return push_off(w,(uint32_t)(w->len-f->start));
	if(!f->key)return fail(w,EINVAL);
	f->key=false;
	return 0;
}

static int write_word(ipcbus_writer*w,uint32_t tag,uint32_t arg,size_t size,size_t*at){
	int r;
	if((r=before_value(w))||(r=reserve(w,size,at)))return r;
	st32(w->buf+*at,tag);
	st32(w->buf+*at+4,arg);
	return 0;
}

int ipcbus_write_null(ipcbus_writer*w){
	size_t at;
	return write_word(w,TAG(IPCBUS_TYPE_NULL,0),0,8,&at);
}

int ipcbus_write_bool(ipcbus_writer*w,bool value){
	size_t at;
	return write_word(w,TAG(IPCBUS_TYPE_BOOL,0),value?1:0,8,&at);
}

int ipcbus_write_int(ipcbus_writer*w,int64_t value){
	size_t at;
	int r;
	if(value>=INT32_MIN&&value<=INT32_MAX)
		return write_word(w,TAG(IPCBUS_TYPE_INTEGER,IPCBUS_VALUE_SMALL),(uint32_t)(int32_t)value,8,&at);
	if((r=write_word(w,TAG(IPCBUS_TYPE_INTEGER,0),0,16,&at)))return r;
	st64(w->buf+at+8,(uint64_t)value);
	return 0;
}

int ipcbus_write_number(ipcbus_writer*w,double value){
	uint64_t bits;
	size_t at;
	int r;
	if((r=write_word(w,TAG(IPCBUS_TYPE_NUMBER,0),0,16,&at)))return r;
	memcpy(&bits,&value,sizeof(bits));
	st64(w->buf+at+8,bits);
	return 0;
}

static int write_bytes(ipcbus_writer*w,uint32_t type,const void*data,size_t len,size_t size){
	size_t at;
	int r;
	if(len>UINT32_MAX)return fail(w,E2BIG);
	if((r=write_word(w,TAG(type,0),(uint32_t)len,size,&at)))return r;
	if(len)memcpy(w->buf+at+8,data,len);
	// the padding, and a string's NUL, are zero
	memset(w->buf+at+8+len,0,size-8-len);
	return 0;
}

int ipcbus_write_stringn(ipcbus_writer*w,const char*str,size_t len){
	if(w->error)return w->error;
	if((len&&!str)||!utf8_valid((const uint8_t*)str,len))return fail(w,EINVAL);
	return write_bytes(w,IPCBUS_TYPE_STRING,str,len,8+round8((uint64_t)len+1));
}

int ipcbus_write_string(ipcbus_writer*w,const char*str){
	return str?ipcbus_write_stringn(w,str,strlen(str)):fail(w,EINVAL);
}

int ipcbus_write_blob(ipcbus_writer*w,const void*data,size_t len){
	if(w->error)return w->error;
	if(len&&!data)return fail(w,EINVAL);
	return write_bytes(w,IPCBUS_TYPE_BLOB,data,len,8+round8(len));
}

static int add_fd(ipcbus_writer*w,int fd,uint32_t*index){
	if(w->error)return w->error;
	if(fd<0)return fail(w,EBADF);
	if(w->nfds>=IPCBUS_MAX_FDS)return fail(w,E2BIG);
	*index=w->nfds;
	w->fds[w->nfds++]=fd;
	return 0;
}

int ipcbus_write_fd(ipcbus_writer*w,int fd){
	uint32_t index;
	size_t at;
	int r;
	if((r=add_fd(w,fd,&index)))return r;
	return write_word(w,TAG(IPCBUS_TYPE_FD,0),index,8,&at);
}

int ipcbus_write_shm(ipcbus_writer*w,int fd,uint64_t offset,uint64_t size,bool writable){
	uint32_t index;
	size_t at;
	int r;
	if(w->error)return w->error;
	if(!size||offset+size<offset)return fail(w,EINVAL);
	if((r=add_fd(w,fd,&index)))return r;
	if((r=write_word(w,TAG(IPCBUS_TYPE_SHM,writable?IPCBUS_VALUE_WRITE:0),index,24,&at)))return r;
	st64(w->buf+at+8,offset);
	st64(w->buf+at+16,size);
	return 0;
}

static int open_container(ipcbus_writer*w,uint8_t type){
	size_t at;
	int r;
	if((r=before_value(w)))return r;
	if(w->depth==IPCBUS_VALUE_DEPTH)return fail(w,EINVAL);
	if((r=reserve(w,16,&at)))return r;
	w->open[w->depth++]=(ipcbus_writer_frame){.start=(uint32_t)at,.first=(uint32_t)w->noffs,.type=type};
	return 0;
}

int ipcbus_write_array_begin(ipcbus_writer*w){
	return open_container(w,IPCBUS_TYPE_ARRAY);
}

int ipcbus_write_map_begin(ipcbus_writer*w){
	return open_container(w,IPCBUS_TYPE_MAP);
}

int ipcbus_write_keyn(ipcbus_writer*w,const char*key,size_t len){
	ipcbus_writer_frame*f;
	size_t at,size;
	int r;
	if(w->error)return w->error;
	if(!w->depth||(f=&w->open[w->depth-1])->type!=IPCBUS_TYPE_MAP||f->key)return fail(w,EINVAL);
	if(len>UINT32_MAX||(len&&!key)||memchr(key,0,len)||!utf8_valid((const uint8_t*)key,len))return fail(w,EINVAL);
	if((r=push_off(w,(uint32_t)(w->len-f->start))))return r;
	size=(size_t)key_size(len);
	if((r=reserve(w,size,&at)))return r;
	st32(w->buf+at,(uint32_t)len);
	if(len)memcpy(w->buf+at+4,key,len);
	memset(w->buf+at+4+len,0,size-4-len);
	f->key=true;
	return 0;
}

int ipcbus_write_key(ipcbus_writer*w,const char*key){
	return key?ipcbus_write_keyn(w,key,strlen(key)):fail(w,EINVAL);
}

typedef struct key_ref{
	const uint8_t*bytes;
	uint32_t len;
}key_ref;

static int ordinal_cmp(const uint8_t*base,const uint32_t*offs,uint32_t a,uint32_t b){
	const uint8_t*ka=base+offs[a],*kb=base+offs[b];
	return key_cmp(ka+4,ld32(ka),kb+4,ld32(kb));
}

static void sift(uint32_t*order,size_t root,size_t n,const uint8_t*base,const uint32_t*offs){
	for(;;){
		size_t c=2*root+1;
		uint32_t t;
		if(c>=n)return;
		if(c+1<n&&ordinal_cmp(base,offs,order[c],order[c+1])<0)c++;
		if(ordinal_cmp(base,offs,order[root],order[c])>=0)return;
		t=order[root];
		order[root]=order[c];
		order[c]=t;
		root=c;
	}
}

// the entries' ordinals by key: insertion sort for the usual few, heapsort beyond
static void sort_keys(uint32_t*order,size_t n,const uint8_t*base,const uint32_t*offs){
	if(n<=16){
		for(size_t i=1;i<n;i++){
			uint32_t o=order[i];
			size_t j=i;
			while(j&&ordinal_cmp(base,offs,order[j-1],o)>0){
				order[j]=order[j-1];
				j--;
			}
			order[j]=o;
		}
		return;
	}
	for(size_t i=n/2;i-->0;)sift(order,i,n,base,offs);
	for(size_t end=n;end-->1;){
		uint32_t t=order[0];
		order[0]=order[end];
		order[end]=t;
		sift(order,0,end,base,offs);
	}
}

static int close_container(ipcbus_writer*w,uint8_t type){
	ipcbus_writer_frame*f;
	uint32_t*offs,*order;
	size_t count,index_bytes,at;
	uint8_t*start;
	int r;
	if(w->error)return w->error;
	if(!w->depth||(f=&w->open[w->depth-1])->type!=type||f->key)return fail(w,EINVAL);
	count=w->noffs-f->first;
	index_bytes=count*(type==IPCBUS_TYPE_MAP?8:4);
	if((r=reserve(w,(size_t)round8(index_bytes),&at)))return r;
	start=w->buf+f->start;
	offs=(uint32_t*)__builtin_assume_aligned(w->buf+at,8);
	memcpy(offs,w->offs+f->first,count*sizeof(*offs));
	if(round8(index_bytes)>index_bytes)memset(w->buf+at+index_bytes,0,4);
	if(type==IPCBUS_TYPE_MAP){
		order=offs+count;
		for(size_t i=0;i<count;i++)order[i]=(uint32_t)i;
		sort_keys(order,count,start,offs);
		for(size_t i=1;i<count;i++)if(!ordinal_cmp(start,offs,order[i-1],order[i]))return fail(w,EEXIST);
	}
	st32(start,TAG(type,0));
	st32(start+4,(uint32_t)count);
	st32(start+8,(uint32_t)(w->len-f->start));
	st32(start+12,(uint32_t)(at-f->start));
	w->noffs=f->first;
	w->depth--;
	return 0;
}

int ipcbus_write_array_end(ipcbus_writer*w){
	return close_container(w,IPCBUS_TYPE_ARRAY);
}

int ipcbus_write_map_end(ipcbus_writer*w){
	return close_container(w,IPCBUS_TYPE_MAP);
}

/*
 * Copy a checked value as it is, then give each descriptor it names a
 * place in this message, walking the copy as the checker would.
 */
unsigned ipcbus_view_depth(ipcbus_view v){
	unsigned deepest=0;
	int type=ipcbus_view_type(v);
	if(type!=IPCBUS_TYPE_ARRAY&&type!=IPCBUS_TYPE_MAP)return 0;
	// a checked value is IPCBUS_VALUE_DEPTH deep at most, which bounds this
	for(size_t i=0,n=ipcbus_view_count(v);i<n;i++){
		unsigned d=ipcbus_view_depth(ipcbus_view_at(v,i));
		if(d>deepest)deepest=d;
	}
	return deepest+1;
}

int ipcbus_write_view(ipcbus_writer*w,ipcbus_view v){
	struct{uint32_t start,count,i;bool map;}st[IPCBUS_VALUE_DEPTH];
	unsigned depth=0;
	uint32_t size;
	size_t at;
	int r;
	if(w->error)return w->error;
	if(!v.at)return fail(w,EINVAL);
	size=value_size(v.at);
	if((r=before_value(w))||(r=reserve(w,size,&at)))return r;
	memcpy(w->buf+at,v.at,size);
	for(uint32_t q=(uint32_t)at;;){
		uint32_t tag=ld32(w->buf+q),type=TAG_TYPE(tag);
		if(type==IPCBUS_TYPE_ARRAY||type==IPCBUS_TYPE_MAP){
			// deep enough on its own, it may not be where it is put
			if(w->depth+depth>=IPCBUS_VALUE_DEPTH)return fail(w,EINVAL);
			st[depth++]=(typeof(st[0])){.start=q,.count=ld32(w->buf+q+4),.map=type==IPCBUS_TYPE_MAP};
		}else if(type==IPCBUS_TYPE_FD||type==IPCBUS_TYPE_SHM){
			uint32_t index=ld32(w->buf+q+4),slot;
			if(!v.fds||index>=v.fds->count||(v.fds->taken&(UINT32_C(1)<<index)))return fail(w,EBADF);
			if((r=add_fd(w,v.fds->fds[index],&slot)))return r;
			st32(w->buf+q+4,slot);
		}
		// on to the next value that is not a container left behind
		for(;;){
			if(!depth)return 0;
			typeof(st[0])*f=&st[depth-1];
			if(f->i==f->count){
				depth--;
				continue;
			}
			q=f->start+ld32(w->buf+f->start+ld32(w->buf+f->start+12)+4*(size_t)f->i);
			if(f->map)q+=(uint32_t)key_size(ld32(w->buf+q));
			f->i++;
			break;
		}
	}
}

int ipcbus_writer_finish(ipcbus_writer*w,const void**data,size_t*len){
	if(w->error)return w->error;
	if(w->depth)return fail(w,EINVAL);
	*data=w->len?w->buf:NULL;
	*len=w->len;
	return 0;
}

/* ---------------------------------------------------------------- trees */

typedef struct map_entry{
	char*key;
	size_t len;
	ipcbus_value*value;
}map_entry;

struct ipcbus_value{
	ipcbus_type type;
	bool writable;
	union{
		bool b;
		int64_t i;
		double n;
		// a STRING keeps a NUL after its bytes
		struct{
			char*data;
			size_t len;
		}bytes;
		struct{
			ipcbus_value**items;
			size_t count;
			size_t cap;
		}array;
		struct{
			map_entry*items;
			size_t count;
			size_t cap;
		}map;
		struct{
			int fd;
			uint64_t offset;
			uint64_t size;
		}h;
	}u;
};

static ipcbus_value*new_value(ipcbus_type type){
	ipcbus_value*v=calloc(1,sizeof(*v));
	if(v)v->type=type;
	return v;
}

ipcbus_value*ipcbus_value_null(void){
	return new_value(IPCBUS_TYPE_NULL);
}

ipcbus_value*ipcbus_value_bool(bool value){
	ipcbus_value*v=new_value(IPCBUS_TYPE_BOOL);
	if(v)v->u.b=value;
	return v;
}

ipcbus_value*ipcbus_value_int(int64_t value){
	ipcbus_value*v=new_value(IPCBUS_TYPE_INTEGER);
	if(v)v->u.i=value;
	return v;
}

ipcbus_value*ipcbus_value_number(double value){
	ipcbus_value*v=new_value(IPCBUS_TYPE_NUMBER);
	if(v)v->u.n=value;
	return v;
}

static ipcbus_value*new_bytes(ipcbus_type type,const void*data,size_t len){
	ipcbus_value*v;
	if((len&&!data)||len>UINT32_MAX)return NULL;
	if(type==IPCBUS_TYPE_STRING&&!utf8_valid(data,len))return NULL;
	if(!(v=new_value(type)))return NULL;
	if(!(v->u.bytes.data=malloc(len+1))){
		free(v);
		return NULL;
	}
	if(len)memcpy(v->u.bytes.data,data,len);
	v->u.bytes.data[len]=0;
	v->u.bytes.len=len;
	return v;
}

ipcbus_value*ipcbus_value_stringn(const char*str,size_t len){
	return new_bytes(IPCBUS_TYPE_STRING,str,len);
}

ipcbus_value*ipcbus_value_string(const char*str){
	return str?new_bytes(IPCBUS_TYPE_STRING,str,strlen(str)):NULL;
}

ipcbus_value*ipcbus_value_blob(const void*data,size_t len){
	return new_bytes(IPCBUS_TYPE_BLOB,data,len);
}

ipcbus_value*ipcbus_value_array(void){
	return new_value(IPCBUS_TYPE_ARRAY);
}

ipcbus_value*ipcbus_value_map(void){
	return new_value(IPCBUS_TYPE_MAP);
}

ipcbus_value*ipcbus_value_fd(int fd){
	ipcbus_value*v;
	if(fd<0||!(v=new_value(IPCBUS_TYPE_FD)))return NULL;
	v->u.h.fd=fd;
	return v;
}

ipcbus_value*ipcbus_value_shm(int fd,uint64_t offset,uint64_t size,bool writable){
	ipcbus_value*v;
	if(fd<0||!size||offset+size<offset||!(v=new_value(IPCBUS_TYPE_SHM)))return NULL;
	v->u.h.fd=fd;
	v->u.h.offset=offset;
	v->u.h.size=size;
	v->writable=writable;
	return v;
}

void ipcbus_value_free(ipcbus_value*v){
	if(!v)return;
	switch(v->type){
		case IPCBUS_TYPE_STRING:
		case IPCBUS_TYPE_BLOB:
			free(v->u.bytes.data);
		break;
		case IPCBUS_TYPE_ARRAY:
			for(size_t i=0;i<v->u.array.count;i++)ipcbus_value_free(v->u.array.items[i]);
			free(v->u.array.items);
		break;
		case IPCBUS_TYPE_MAP:
			for(size_t i=0;i<v->u.map.count;i++){
				free(v->u.map.items[i].key);
				ipcbus_value_free(v->u.map.items[i].value);
			}
			free(v->u.map.items);
		break;
		default:break;
	}
	free(v);
}

ipcbus_type ipcbus_value_type(const ipcbus_value*v){
	return v?v->type:IPCBUS_TYPE_INVALID;
}

size_t ipcbus_value_count(const ipcbus_value*v){
	if(!v)return 0;
	if(v->type==IPCBUS_TYPE_ARRAY)return v->u.array.count;
	if(v->type==IPCBUS_TYPE_MAP)return v->u.map.count;
	return 0;
}

static bool grow(void**items,size_t*cap,size_t count,size_t size){
	size_t want;
	void*grown;
	if(count<*cap)return true;
	want=*cap?*cap*2:4;
	if(!(grown=realloc(*items,want*size)))return false;
	*items=grown;
	*cap=want;
	return true;
}

int ipcbus_value_append(ipcbus_value*array,ipcbus_value*item){
	if(!array||array->type!=IPCBUS_TYPE_ARRAY||!item){
		ipcbus_value_free(item);
		return EINVAL;
	}
	if(!grow((void**)&array->u.array.items,&array->u.array.cap,array->u.array.count,sizeof(*array->u.array.items))){
		ipcbus_value_free(item);
		return ENOMEM;
	}
	array->u.array.items[array->u.array.count++]=item;
	return 0;
}

static map_entry*find_entry(const ipcbus_value*map,const char*key,size_t len){
	for(size_t i=0;i<map->u.map.count;i++){
		map_entry*e=&map->u.map.items[i];
		if(e->len==len&&!memcmp(e->key,key,len))return e;
	}
	return NULL;
}

// a key known not to be in map yet, of len bytes, added with item, which it takes
static int map_add(ipcbus_value*map,const char*key,size_t len,ipcbus_value*item){
	map_entry*e;
	if(!grow((void**)&map->u.map.items,&map->u.map.cap,map->u.map.count,sizeof(*map->u.map.items))){
		ipcbus_value_free(item);
		return ENOMEM;
	}
	e=&map->u.map.items[map->u.map.count];
	if(!(e->key=malloc(len+1))){
		ipcbus_value_free(item);
		return ENOMEM;
	}
	memcpy(e->key,key,len);
	e->key[len]=0;
	e->len=len;
	e->value=item;
	map->u.map.count++;
	return 0;
}

int ipcbus_value_set(ipcbus_value*map,const char*key,ipcbus_value*item){
	map_entry*e;
	size_t len;
	if(!map||map->type!=IPCBUS_TYPE_MAP||!key||!item||!utf8_valid((const uint8_t*)key,len=strlen(key))){
		ipcbus_value_free(item);
		return EINVAL;
	}
	if((e=find_entry(map,key,len))){
		ipcbus_value_free(e->value);
		e->value=item;
		return 0;
	}
	return map_add(map,key,len,item);
}

ipcbus_value*ipcbus_value_at(const ipcbus_value*array,size_t i){
	if(!array||array->type!=IPCBUS_TYPE_ARRAY||i>=array->u.array.count)return NULL;
	return array->u.array.items[i];
}

ipcbus_value*ipcbus_value_get(const ipcbus_value*map,const char*key){
	map_entry*e;
	if(!map||map->type!=IPCBUS_TYPE_MAP||!key)return NULL;
	e=find_entry(map,key,strlen(key));
	return e?e->value:NULL;
}

const char*ipcbus_value_key_at(const ipcbus_value*map,size_t i){
	if(!map||map->type!=IPCBUS_TYPE_MAP||i>=map->u.map.count)return NULL;
	return map->u.map.items[i].key;
}

bool ipcbus_value_as_bool(const ipcbus_value*v,bool*out){
	if(!v||v->type!=IPCBUS_TYPE_BOOL)return false;
	*out=v->u.b;
	return true;
}

bool ipcbus_value_as_int(const ipcbus_value*v,int64_t*out){
	if(!v||v->type!=IPCBUS_TYPE_INTEGER)return false;
	*out=v->u.i;
	return true;
}

bool ipcbus_value_as_number(const ipcbus_value*v,double*out){
	if(v&&v->type==IPCBUS_TYPE_INTEGER){
		*out=(double)v->u.i;
		return true;
	}
	if(!v||v->type!=IPCBUS_TYPE_NUMBER)return false;
	*out=v->u.n;
	return true;
}

const char*ipcbus_value_as_string(const ipcbus_value*v,size_t*len){
	if(!v||v->type!=IPCBUS_TYPE_STRING)return NULL;
	if(len)*len=v->u.bytes.len;
	return v->u.bytes.data;
}

const void*ipcbus_value_as_blob(const ipcbus_value*v,size_t*len){
	if(!v||v->type!=IPCBUS_TYPE_BLOB)return NULL;
	if(len)*len=v->u.bytes.len;
	return v->u.bytes.data;
}

int ipcbus_value_as_fd(const ipcbus_value*v){
	return v&&v->type==IPCBUS_TYPE_FD?v->u.h.fd:-1;
}

bool ipcbus_value_as_shm(const ipcbus_value*v,ipcbus_shm_ref*out){
	if(!v||v->type!=IPCBUS_TYPE_SHM)return false;
	out->fd=v->u.h.fd;
	out->offset=v->u.h.offset;
	out->size=v->u.h.size;
	out->writable=v->writable;
	return true;
}

int ipcbus_value_write(const ipcbus_value*v,ipcbus_writer*w){
	if(!v)return fail(w,EINVAL);
	switch(v->type){
		case IPCBUS_TYPE_NULL:return ipcbus_write_null(w);
		case IPCBUS_TYPE_BOOL:return ipcbus_write_bool(w,v->u.b);
		case IPCBUS_TYPE_INTEGER:return ipcbus_write_int(w,v->u.i);
		case IPCBUS_TYPE_NUMBER:return ipcbus_write_number(w,v->u.n);
		case IPCBUS_TYPE_STRING:return ipcbus_write_stringn(w,v->u.bytes.data,v->u.bytes.len);
		case IPCBUS_TYPE_BLOB:return ipcbus_write_blob(w,v->u.bytes.data,v->u.bytes.len);
		case IPCBUS_TYPE_FD:return ipcbus_write_fd(w,v->u.h.fd);
		case IPCBUS_TYPE_SHM:return ipcbus_write_shm(w,v->u.h.fd,v->u.h.offset,v->u.h.size,v->writable);
		case IPCBUS_TYPE_ARRAY:
			ipcbus_write_array_begin(w);
			for(size_t i=0;i<v->u.array.count;i++)ipcbus_value_write(v->u.array.items[i],w);
			return ipcbus_write_array_end(w);
		case IPCBUS_TYPE_MAP:
			ipcbus_write_map_begin(w);
			for(size_t i=0;i<v->u.map.count;i++){
				ipcbus_write_keyn(w,v->u.map.items[i].key,v->u.map.items[i].len);
				ipcbus_value_write(v->u.map.items[i].value,w);
			}
			return ipcbus_write_map_end(w);
		default:return fail(w,EINVAL);
	}
}

ipcbus_value*ipcbus_value_from_view(ipcbus_view v){
	ipcbus_value*copy=NULL;
	ipcbus_shm_ref shm;
	const void*data;
	int64_t i;
	double n;
	size_t len=0;
	bool b;
	switch(ipcbus_view_type(v)){
		case IPCBUS_TYPE_NULL:return ipcbus_value_null();
		case IPCBUS_TYPE_BOOL:return ipcbus_view_bool(v,&b)?ipcbus_value_bool(b):NULL;
		case IPCBUS_TYPE_INTEGER:return ipcbus_view_int(v,&i)?ipcbus_value_int(i):NULL;
		case IPCBUS_TYPE_NUMBER:return ipcbus_view_number(v,&n)?ipcbus_value_number(n):NULL;
		case IPCBUS_TYPE_STRING:
			data=ipcbus_view_string(v,&len);
			return ipcbus_value_stringn(data,len);
		case IPCBUS_TYPE_BLOB:
			data=ipcbus_view_blob(v,&len);
			return ipcbus_value_blob(data,len);
		case IPCBUS_TYPE_FD:return ipcbus_value_fd(ipcbus_view_fd(v));
		case IPCBUS_TYPE_SHM:
			if(!ipcbus_view_shm(v,&shm))return NULL;
			return ipcbus_value_shm(shm.fd,shm.offset,shm.size,shm.writable);
		case IPCBUS_TYPE_ARRAY:
			if(!(copy=ipcbus_value_array()))return NULL;
			for(size_t k=0;k<ipcbus_view_count(v);k++){
				ipcbus_value*item=ipcbus_value_from_view(ipcbus_view_at(v,k));
				if(!item||ipcbus_value_append(copy,item))goto fail;
			}
			return copy;
		case IPCBUS_TYPE_MAP:
			if(!(copy=ipcbus_value_map()))return NULL;
			/*
			 * A checked map has each key once: added as they come, not each
			 * looked for among those before, which a map of tens of thousands
			 * of keys would make billions of comparisons.
			 */
			for(size_t k=0;k<ipcbus_view_count(v);k++){
				const char*key=ipcbus_view_key_at(v,k,&len);
				ipcbus_value*item=ipcbus_value_from_view(ipcbus_view_at(v,k));
				if(!key)ipcbus_value_free(item);
				if(!item||!key||map_add(copy,key,len,item))goto fail;
			}
			return copy;
		default:return NULL;
	}
	fail:
	ipcbus_value_free(copy);
	return NULL;
}
