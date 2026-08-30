/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Userspace heap
 *
 * A first fit allocator over brk(2). These were all abort() stubs, so any
 * program that allocated died silently in a spin loop rather than producing
 * a diagnostic; printf allocates, so nothing could print either.
 *
 */

#include<stdlib.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<syscall.h>

#define HEAP_ALIGN 16
#define HEAP_MAGIC 0x55484541U // "UHEA"
// how much to ask brk for at a time, so every allocation is not a syscall
#define HEAP_GROW  (64*1024)

typedef struct block block;
struct block{
	uint32_t magic;
	uint32_t used;
	// payload bytes, not counting this header
	size_t size;
	block*next;
	/*
	 * For a block produced by memalign this points at the real allocation
	 * the aligned payload was carved out of, so free() can hand the whole
	 * thing back. NULL for an ordinary block.
	 */
	block*host;
}cdecl_attr(aligned(HEAP_ALIGN));

/*
 * The header has to be a whole number of alignment units, otherwise every
 * other payload comes out 8 mod 16 and a 16 byte access on it faults.
 */
_Static_assert(sizeof(block)%HEAP_ALIGN==0,"block header breaks payload alignment");

static block*heap_head=NULL;
static uintptr_t heap_end=0;
static volatile int heap_lock;

extern void __pthread_cancel_unsafe_enter(void);
extern void __pthread_cancel_unsafe_leave(void);

static void heap_lock_acquire(void){
	__pthread_cancel_unsafe_enter();
	while(__atomic_exchange_n(&heap_lock,1,__ATOMIC_ACQUIRE))
		__asm__ volatile("yield" ::: "memory");
}

static void heap_lock_release(void){
	__atomic_store_n(&heap_lock,0,__ATOMIC_RELEASE);
	__pthread_cancel_unsafe_leave();
}

static size_t align_up(size_t v,size_t a){
	return (v+a-1)&~(a-1);
}

// move the program break out and return the memory that appeared
static void*heap_grow(size_t want){
	uintptr_t cur,next;
	want=align_up(want+sizeof(block),HEAP_GROW);
	cur=(uintptr_t)syscall(214,0);
	if(!cur)return NULL;
	next=(uintptr_t)syscall(214,cur+want);
	// brk returns the break it settled on, which is the old one on failure
	if(next<cur+want)return NULL;
	heap_end=next;
	return (void*)cur;
}

static block*block_new(size_t size){
	block*b;
	if(!(b=heap_grow(size)))return NULL;
	b->magic=HEAP_MAGIC;
	b->used=0;
	// claim everything brk actually gave us, not just what was asked for
	b->size=heap_end-(uintptr_t)b-sizeof(block);
	b->next=NULL;
	b->host=NULL;
	return b;
}

// carve want bytes off the front of b, leaving the rest as a free block
static void block_split(block*b,size_t want){
	block*n;
	if(b->size<want+sizeof(block)+HEAP_ALIGN)return;
	n=(block*)((char*)b+sizeof(block)+want);
	n->magic=HEAP_MAGIC;
	n->used=0;
	n->size=b->size-want-sizeof(block);
	n->next=b->next;
	n->host=NULL;
	b->next=n;
	b->size=want;
}

static void*malloc_unlocked(size_t size){
	block*b,*last=NULL;
	if(size==0)return NULL;
	size=align_up(size,HEAP_ALIGN);
	for(b=heap_head;b;last=b,b=b->next){
		if(b->used)continue;
		if(b->size<size)continue;
		block_split(b,size);
		b->used=1;
		return (char*)b+sizeof(block);
	}
	if(!(b=block_new(size)))return NULL;
	if(last)last->next=b;
	else heap_head=b;
	block_split(b,size);
	b->used=1;
	return (char*)b+sizeof(block);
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

static void free_unlocked(void*buffer){
	block*b,*n;
	if(!buffer)return;
	b=(block*)((char*)buffer-sizeof(block));
	if(b->magic!=HEAP_MAGIC)return;
	/*
	 * An aligned allocation's header sits inside the real block and is not
	 * on the free list, so releasing it directly would lose the whole
	 * backing allocation. Follow it back to the real one.
	 */
	if(b->host){
		block*host=b->host;
		b->magic=0;
		free_unlocked((char*)host+sizeof(block));
		return;
	}
	b->used=0;
	// fold the following block in when it is free and adjacent
	while((n=b->next)&&!n->used){
		if((char*)b+sizeof(block)+b->size!=(char*)n)break;
		b->size+=n->size+sizeof(block);
		b->next=n->next;
	}
}

void free(void*buffer){
	heap_lock_acquire();
	free_unlocked(buffer);
	heap_lock_release();
}

void*realloc(void*buffer,size_t size){
	void*p;
	block*b;
	if(!buffer)return malloc(size);
	if(size==0){
		free(buffer);
		return NULL;
	}
	heap_lock_acquire();
	b=(block*)((char*)buffer-sizeof(block));
	if(b->magic!=HEAP_MAGIC){
		heap_lock_release();
		return NULL;
	}
	if(b->size>=size){
		heap_lock_release();
		return buffer;
	}
	if(!(p=malloc_unlocked(size))){
		heap_lock_release();
		return NULL;
	}
	memcpy(p,buffer,b->size);
	free_unlocked(buffer);
	heap_lock_release();
	return p;
}

void*memalign(size_t align,size_t size){
	uintptr_t raw,aligned;
	block*b;
	if(align<=HEAP_ALIGN)return malloc(size);
	if(align&(align-1))return NULL;
	heap_lock_acquire();
	/*
	 * Over allocate and place the payload on the boundary, keeping a whole
	 * header directly in front of it so free() still finds a block. That
	 * header records the real allocation so free() can release it all.
	 */
	if(!(raw=(uintptr_t)malloc_unlocked(size+align+sizeof(block)))){
		heap_lock_release();
		return NULL;
	}
	aligned=align_up(raw+sizeof(block),align);
	if(aligned==raw){
		heap_lock_release();
		return (void*)raw;
	}
	b=(block*)(aligned-sizeof(block));
	b->magic=HEAP_MAGIC;
	b->used=1;
	b->size=size;
	b->next=NULL;
	b->host=(block*)(raw-sizeof(block));
	heap_lock_release();
	return (void*)aligned;
}
