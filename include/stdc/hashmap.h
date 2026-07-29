/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Intrusive chained hash table
 *
 * A bucket array of list chains over the same list node the rest of the tree
 * uses, so an entry needs no allocation of its own and removing one is the
 * O(1) pointer surgery a doubly linked node is actually good at.
 *
 * The table stores no keys and does no comparing: it hands back the chain an
 * entry would be in, and the caller compares whatever its key happens to be.
 * That is what keeps it usable for names, ids and pointers alike without a
 * callback per operation.
 *
 * Typical use:
 *
 *     uint64_t h=hash_string(name);
 *     for(list*l=hashmap_bucket(&m,h);l;l=list_next(l)){
 *         container_val(e,l,my_entry,hnode);
 *         if(strcmp(e->name,name)==0)return e;
 *     }
 *
 */

#ifndef _HASHMAP_H
#define _HASHMAP_H
#ifdef __cplusplus
extern "C"{
#endif

#if defined(HAVE_list)&&defined(HAVE_size_t)&&defined(HAVE_uint64_t)
typedef struct hashmap{
	// nbuckets is always a power of two, so the modulo is a mask
	list**buckets;
	size_t nbuckets;
	size_t count;
}hashmap;
#define HAVE_hashmap
#define hashmap_initiator (hashmap){NULL,0,0}

/*
 * How many entries per bucket the table tolerates before doubling. Chains
 * longer than this stop being O(1) in any useful sense.
 */
#define HASHMAP_LOAD 2

/*
 * libc/extend/hashmap.c: allocate the bucket array. nbuckets is rounded up to
 * a power of two, and zero means a small default. Returns 0 or an errno.
 */
extern int hashmap_init(hashmap*m,size_t nbuckets);

// libc/extend/hashmap.c: release the bucket array, the entries are the caller's
extern void hashmap_free(hashmap*m);

// libc/extend/hashmap.c: the chain a hash falls in, NULL when there is none
extern list*hashmap_bucket(hashmap*m,uint64_t hash);

/*
 * libc/extend/hashmap.c: link an entry into its chain. The caller has already
 * checked the key is not present; the table cannot do that for it.
 */
extern void hashmap_add(hashmap*m,list*node,uint64_t hash);

// libc/extend/hashmap.c: unlink an entry from its chain
extern void hashmap_del(hashmap*m,list*node,uint64_t hash);

#if defined(HAVE_bool)
/*
 * libc/extend/hashmap.c: does the table want to grow? Growing has to rehash
 * every entry, which means walking them, which only the owner knows how to
 * do, so this reports rather than acts.
 */
extern bool hashmap_should_grow(hashmap*m);

/*
 * libc/extend/hashmap.c: swap in a bigger bucket array, leaving the old one
 * for the caller to walk and re-add from. On failure the table is unchanged
 * and the caller simply keeps the longer chains.
 */
extern int hashmap_grow(hashmap*m,list***old_buckets,size_t*old_count);
#endif
#endif

#if defined(HAVE_uint64_t)&&defined(HAVE_size_t)
/*
 * FNV-1a. Cheap, no table, and good enough for short keys like file names
 * and device ids, which is all this is ever asked to hash.
 */
extern uint64_t hash_bytes(const void*data,size_t len);
extern uint64_t hash_string(const char*str);
#endif

#ifdef __cplusplus
}
#endif
#endif
