/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Intrusive chained hash table
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<hashmap.h>

// small enough that a table nobody fills costs almost nothing
#define HASHMAP_DEFAULT 16

#define FNV_OFFSET UINT64_C(0xCBF29CE484222325)
#define FNV_PRIME  UINT64_C(0x100000001B3)

uint64_t hash_bytes(const void*data,size_t len){
	size_t i;
	uint64_t h=FNV_OFFSET;
	const unsigned char*p=data;
	if(unlikely(!p))return h;
	for(i=0;i<len;i++){
		h^=p[i];
		h*=FNV_PRIME;
	}
	return h;
}

uint64_t hash_string(const char*str){
	uint64_t h=FNV_OFFSET;
	if(unlikely(!str))return h;
	while(*str){
		h^=(unsigned char)*str++;
		h*=FNV_PRIME;
	}
	return h;
}

// the next power of two at or above n, so the modulo can be a mask
static size_t round_pow2(size_t n){
	size_t v=1;
	while(v<n)v<<=1;
	return v;
}

int hashmap_init(hashmap*m,size_t nbuckets){
	if(unlikely(!m))ERET(EINVAL);
	if(nbuckets==0)nbuckets=HASHMAP_DEFAULT;
	nbuckets=round_pow2(nbuckets);
	if(unlikely(!(m->buckets=zalloc(nbuckets*sizeof(list*)))))ERET(ENOMEM);
	m->nbuckets=nbuckets;
	m->count=0;
	return 0;
}

void hashmap_free(hashmap*m){
	if(unlikely(!m))return;
	if(m->buckets)free(m->buckets);
	m->buckets=NULL;
	m->nbuckets=0;
	m->count=0;
}

list*hashmap_bucket(hashmap*m,uint64_t hash){
	if(unlikely(!m||!m->buckets||m->nbuckets==0))return NULL;
	return m->buckets[hash&(m->nbuckets-1)];
}

void hashmap_add(hashmap*m,list*node,uint64_t hash){
	size_t i;
	if(unlikely(!m||!node||!m->buckets))return;
	i=hash&(m->nbuckets-1);
	// the head of the chain, because order in a bucket means nothing
	list_obj_insert(&m->buckets[i],node);
	m->count++;
}

void hashmap_del(hashmap*m,list*node,uint64_t hash){
	size_t i;
	if(unlikely(!m||!node||!m->buckets))return;
	i=hash&(m->nbuckets-1);
	list_obj_strip(&m->buckets[i],node);
	if(likely(m->count>0))m->count--;
}

bool hashmap_should_grow(hashmap*m){
	if(unlikely(!m||!m->buckets||m->nbuckets==0))return false;
	return m->count>m->nbuckets*HASHMAP_LOAD;
}

/*
 * Growing cannot be done here on its own: rehashing means visiting every
 * entry, and only the owner knows how to walk them or how to hash their key.
 * So this installs a bigger, empty array and hands the old one back for the
 * caller to drain.
 */
int hashmap_grow(hashmap*m,list***old_buckets,size_t*old_count){
	list**fresh;
	size_t want;
	if(unlikely(!m||!old_buckets||!old_count))ERET(EINVAL);
	want=m->nbuckets?m->nbuckets*2:HASHMAP_DEFAULT;
	if(unlikely(!(fresh=zalloc(want*sizeof(list*)))))ERET(ENOMEM);
	*old_buckets=m->buckets;
	*old_count=m->nbuckets;
	m->buckets=fresh;
	m->nbuckets=want;
	m->count=0;
	return 0;
}
