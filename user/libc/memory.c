/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Userspace heap
 *
 * Chunks over brk(2), each with a header saying its size and whether it
 * and the one before it are in use, and the size of the one before when
 * that is free, so a chunk freed merges with both its neighbours at once.
 * Free chunks are kept in bins by size: one for every 16 bytes up to a
 * kilobyte, one for every power of two past that, a bitmap saying which
 * hold any. So an allocation looks at a bin or two, not at every block
 * there is, however many a program holds; a first fit walk over them all
 * made a program with a hundred thousand of them a hundred thousand times
 * slower.
 *
 * Each run of memory brk gives ends in a fence, a header in use of size
 * nothing, which nothing merges across. Allocations of 256 KiB and more
 * are mappings of their own, given back to the system when freed.
 */

#include<defines.h>
#include<limits.h>
#include<stdlib.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<platform.h>
#include<string.h>
#include<syscall.h>
#include<sys/mman.h>

#define HEAP_ALIGN 16
// how much to ask brk for at a time, so every allocation is not a syscall
#define HEAP_GROW  (64*1024)
// allocations this large are mappings of their own
#define MMAP_THRESHOLD (256*1024)
// brk: the generic number is taken by setgid on 32 bit ARM, which has one of its own
#if defined(__arm__)
#define SYS_brk 45
#elif defined(__x86_64__)
#define SYS_brk 12
#else
#define SYS_brk 214
#endif

/*
 * The chunk is in use, the one before it is, it is a mapping of its own;
 * for a mapping prev_size says how far into it the chunk begins.
 */
#define C_INUSE   ((size_t)1)
#define C_PINUSE  ((size_t)2)
#define C_MMAPPED ((size_t)4)
#define C_FLAGS   ((size_t)15)

typedef struct chunk chunk;
struct chunk{
	// the size of the chunk before, only while that one is free
	size_t prev_size;
	// the whole chunk with this header, a multiple of 16, and the flags
	size_t size;
	// only while free: its neighbours in its bin
	chunk*fd;
	chunk*bk;
}cdecl_attr(aligned(HEAP_ALIGN));

// the header: what an allocation's payload follows
#define HEADER ((size_t)offsetof(chunk,fd)<HEAP_ALIGN?(size_t)HEAP_ALIGN:(size_t)offsetof(chunk,fd))
_Static_assert(HEADER%HEAP_ALIGN==0,"chunk header breaks payload alignment");
// a free chunk holds its links
#define MIN_CHUNK ((size_t)(sizeof(chunk)<2*HEAP_ALIGN?2*HEAP_ALIGN:sizeof(chunk)))

#define SMALL_BINS 64
#define LARGE_BINS (sizeof(size_t)*8)
#define BINS (SMALL_BINS+LARGE_BINS)

static chunk bins[BINS];
static uint64_t bin_map[(BINS+63)/64];
static bool bins_ready;
// the fence of the last run brk gave, and where the break was left
static chunk*fence;
static uintptr_t heap_end;
static volatile int heap_lock;

extern void __pthread_cancel_unsafe_enter(void);
extern void __pthread_cancel_unsafe_leave(void);

static void heap_lock_acquire(void){
	__pthread_cancel_unsafe_enter();
	while(__atomic_exchange_n(&heap_lock,1,__ATOMIC_ACQUIRE))
		cpu_relax();
}

static void heap_lock_release(void){
	__atomic_store_n(&heap_lock,0,__ATOMIC_RELEASE);
	__pthread_cancel_unsafe_leave();
}

static size_t align_up(size_t v,size_t a){
	return (v+a-1)&~(a-1);
}

static size_t csize(const chunk*c){
	return c->size&~C_FLAGS;
}

static chunk*next_of(chunk*c){
	return (chunk*)((char*)c+csize(c));
}

static void*payload(chunk*c){
	return (char*)c+HEADER;
}

static chunk*chunk_of(void*p){
	return (chunk*)((char*)p-HEADER);
}

// what chunk size holds n bytes; 0 when none can
static size_t request(size_t n){
	if(n>SIZE_MAX-HEADER-HEAP_ALIGN)return 0;
	n=align_up(n+HEADER,HEAP_ALIGN);
	return n<MIN_CHUNK?MIN_CHUNK:n;
}

static unsigned bin_of(size_t size){
	unsigned log=0;
	if(size<SMALL_BINS*HEAP_ALIGN)return (unsigned)(size/HEAP_ALIGN);
	while((size>>log)>1)log++;
	// 1024 and up, a bin for each power of two
	return SMALL_BINS+log-10;
}

static void bins_init(void){
	for(unsigned i=0;i<BINS;i++)bins[i].fd=bins[i].bk=&bins[i];
	bins_ready=true;
}

static void bin_insert(chunk*c){
	unsigned i=bin_of(csize(c));
	chunk*head=&bins[i];
	c->fd=head->fd;
	c->bk=head;
	head->fd->bk=c;
	head->fd=c;
	bin_map[i/64]|=UINT64_C(1)<<(i%64);
}

static void bin_remove(chunk*c){
	unsigned i=bin_of(csize(c));
	c->fd->bk=c->bk;
	c->bk->fd=c->fd;
	if(bins[i].fd==&bins[i])bin_map[i/64]&=~(UINT64_C(1)<<(i%64));
}

// c free with its size and flags set: the next chunk is told, as its prev_size and flag say
static void mark_free(chunk*c){
	chunk*n=next_of(c);
	c->size&=~C_INUSE;
	n->prev_size=csize(c);
	n->size&=~C_PINUSE;
}

static void mark_used(chunk*c){
	c->size|=C_INUSE;
	next_of(c)->size|=C_PINUSE;
}

// free chunk c merged with free neighbours, and binned
static void release(chunk*c){
	chunk*n=next_of(c);
	if(!(n->size&C_INUSE)){
		bin_remove(n);
		c->size+=csize(n);
	}
	if(!(c->size&C_PINUSE)){
		chunk*p=(chunk*)((char*)c-c->prev_size);
		bin_remove(p);
		p->size+=csize(c);
		c=p;
	}
	mark_free(c);
	bin_insert(c);
}

// keep size bytes of in-use chunk c, the rest freed
static void trim(chunk*c,size_t size){
	chunk*rest;
	if(csize(c)<size+MIN_CHUNK)return;
	rest=(chunk*)((char*)c+size);
	rest->size=(csize(c)-size)|C_PINUSE|C_INUSE;
	c->size=size|(c->size&C_FLAGS);
	release(rest);
}

// a run of memory more from brk, binned
static bool heap_grow(size_t size){
	uintptr_t cur,next,end;
	size_t want=align_up(size+3*HEADER,HEAP_GROW);
	chunk*c;
	cur=(uintptr_t)syscall(SYS_brk,0);
	if(!cur||cur>UINTPTR_MAX-want)return false;
	next=(uintptr_t)syscall(SYS_brk,cur+want);
	// brk returns the break it settled on, which is the old one on failure
	if(next<cur+want)return false;
	// the break need not be aligned: the fence is, at the end of what is
	end=next&~(uintptr_t)(HEAP_ALIGN-1);
	if(fence&&cur==heap_end){
		// right after the last run: its fence becomes the start of this
		c=fence;
		c->size=(end-HEADER-(uintptr_t)c)|(c->size&C_PINUSE)|C_INUSE;
	}else{
		// nothing before it to merge with
		c=(chunk*)align_up(cur,HEAP_ALIGN);
		c->size=(end-HEADER-(uintptr_t)c)|C_PINUSE|C_INUSE;
	}
	fence=(chunk*)(end-HEADER);
	fence->size=C_INUSE;
	heap_end=next;
	release(c);
	return true;
}

// the first bin from i on that holds anything, BINS for none
static unsigned bin_next(unsigned i){
	while(i<BINS){
		uint64_t word=bin_map[i/64]>>(i%64);
		if(word)return i+(unsigned)__builtin_ctzll(word);
		i=(i/64+1)*64;
	}
	return BINS;
}

/*
 * A free chunk of size bytes at least, out of its bin; NULL for none. A
 * small bin holds one size, so its first fits; a large one holds sizes
 * from its power of two up, so any chunk of a larger bin fits, and only
 * when there is none are the ones of size's own bin looked through.
 */
static chunk*bin_take(size_t size){
	unsigned own=bin_of(size),i=bin_next(own<SMALL_BINS?own:own+1);
	chunk*c;
	if(i<BINS){
		c=bins[i].fd;
		bin_remove(c);
		return c;
	}
	if(own>=SMALL_BINS&&own<BINS)for(c=bins[own].fd;c!=&bins[own];c=c->fd)if(csize(c)>=size){
		bin_remove(c);
		return c;
	}
	return NULL;
}

static void*map_large(size_t size){
	size_t len=align_up(size,4096);
	chunk*c=mmap(NULL,len,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(c==MAP_FAILED)return NULL;
	c->prev_size=0;
	c->size=len|C_MMAPPED|C_INUSE;
	return payload(c);
}

static void*malloc_unlocked(size_t n){
	size_t size;
	chunk*c;
	if(!n||!(size=request(n)))return NULL;
	if(size>=MMAP_THRESHOLD)return map_large(size);
	if(!bins_ready)bins_init();
	if(!(c=bin_take(size))){
		if(!heap_grow(size)||!(c=bin_take(size)))return NULL;
	}
	mark_used(c);
	trim(c,size);
	return payload(c);
}

void*malloc(size_t size){
	void*result;
	heap_lock_acquire();
	result=malloc_unlocked(size);
	heap_lock_release();
	return result;
}

void*calloc(size_t nmemb,size_t size){
	void*p;
	size_t total=nmemb*size;
	if(nmemb&&total/nmemb!=size)return NULL;
	if((p=malloc(total)))memset(p,0,total);
	return p;
}

void*zalloc(size_t size){
	return calloc(1,size);
}

// what is not one of ours, or not in use, is left alone, as a double free is
static bool owned(chunk*c){
	size_t size=csize(c);
	// the one flag bit no chunk sets
	if(!(c->size&C_INUSE)||(c->size&8)||size<MIN_CHUNK)return false;
	return (c->size&C_MMAPPED)||(next_of(c)->size&C_PINUSE);
}

static void free_unlocked(void*buffer){
	chunk*c;
	if(!buffer)return;
	c=chunk_of(buffer);
	if(!owned(c))return;
	if(c->size&C_MMAPPED){
		munmap((char*)c-c->prev_size,csize(c)+c->prev_size);
		return;
	}
	release(c);
}

void free(void*buffer){
	heap_lock_acquire();
	free_unlocked(buffer);
	heap_lock_release();
}

void*realloc(void*buffer,size_t n){
	size_t size;
	chunk*c,*next;
	void*p;
	if(!buffer)return malloc(n);
	if(!n){
		free(buffer);
		return NULL;
	}
	if(!(size=request(n)))return NULL;
	heap_lock_acquire();
	c=chunk_of(buffer);
	if(!owned(c)){
		heap_lock_release();
		return NULL;
	}
	if(!(c->size&C_MMAPPED)){
		// in place: it fits, or it does with the free chunk after it
		next=next_of(c);
		if(csize(c)<size&&!(next->size&C_INUSE)&&csize(c)+csize(next)>=size){
			bin_remove(next);
			c->size+=csize(next);
			mark_used(c);
		}
		if(csize(c)>=size){
			trim(c,size);
			heap_lock_release();
			return buffer;
		}
	}else if(csize(c)-HEADER>=n){
		heap_lock_release();
		return buffer;
	}
	if(!(p=malloc_unlocked(n))){
		heap_lock_release();
		return NULL;
	}
	memcpy(p,buffer,csize(c)-HEADER<n?csize(c)-HEADER:n);
	free_unlocked(buffer);
	heap_lock_release();
	return p;
}

void*memalign(size_t align,size_t n){
	size_t size;
	chunk*c,*at;
	uintptr_t aligned;
	char*raw;
	if(align<=HEAP_ALIGN)return malloc(n);
	if(align&(align-1)||!(size=request(n))||size>SIZE_MAX-align-MIN_CHUNK)return NULL;
	if(request(size+align+MIN_CHUNK)>=MMAP_THRESHOLD){
		// what the heap would not hold is mapped with room to align it within the mapping, no lock taken
		size_t len=align_up(size+align,4096);
		char*map=mmap(NULL,len,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(map==MAP_FAILED)return NULL;
		aligned=align_up((uintptr_t)map+HEADER,align);
		// the header right before the payload, saying how far into the mapping it is
		at=chunk_of((void*)aligned);
		at->prev_size=(size_t)((char*)at-map);
		at->size=(len-at->prev_size)|C_MMAPPED|C_INUSE;
		return (void*)aligned;
	}
	heap_lock_acquire();
	/*
	 * Enough for the payload on the boundary, with room before it for a
	 * free chunk of what comes first; that is freed, and so is what is
	 * left after, so the aligned chunk is an ordinary one to free.
	 */
	if(!(raw=malloc_unlocked(size+align+MIN_CHUNK))){
		heap_lock_release();
		return NULL;
	}
	c=chunk_of(raw);
	aligned=align_up((uintptr_t)raw,align);
	if(aligned!=(uintptr_t)raw){
		size_t lead;
		while((lead=aligned-(uintptr_t)raw)<MIN_CHUNK)aligned+=align;
		at=chunk_of((void*)aligned);
		at->size=(csize(c)-lead)|C_INUSE;
		c->size=lead|(c->size&C_PINUSE)|C_INUSE;
		mark_used(at);
		release(c);
		c=at;
	}
	trim(c,size);
	heap_lock_release();
	return payload(c);
}
