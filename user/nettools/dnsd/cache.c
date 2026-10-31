/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"dnsd.h"

static void entry_free(dnsd_cache_entry*entry){
	free(entry->packet);
	memset(entry,0,sizeof(*entry));
}

static void expire(dnsd*d,uint64_t now){
	for(size_t i=0;i<ARRAY_SIZE(d->cache);i++){
		dnsd_cache_entry*entry=&d->cache[i];
		if(!entry->used||entry->expire_ms>now)continue;
		d->cache_bytes-=entry->length;
		entry_free(entry);
		if(d->ncache)d->ncache--;
	}
}

static dnsd_cache_entry*oldest_used(dnsd*d){
	dnsd_cache_entry*oldest=NULL;
	for(size_t i=0;i<ARRAY_SIZE(d->cache);i++){
		dnsd_cache_entry*entry=&d->cache[i];
		if(!entry->used)continue;
		if(!oldest||entry->last_ms<oldest->last_ms)oldest=entry;
	}
	return oldest;
}

int dnsd_cache_lookup(dnsd*d,const char*name,uint16_t type,uint16_t class_,
	uint64_t scope,uint64_t generation,uint8_t*out,size_t capacity,
	size_t*length){
	uint64_t now=net_now_ms();
	for(size_t i=0;i<ARRAY_SIZE(d->cache);i++){
		dnsd_cache_entry*entry=&d->cache[i];
		if(!entry->used||entry->type!=type||entry->class_!=class_||
		   entry->scope!=scope||entry->generation!=generation||
		   !dns_wire_name_equal(entry->name,name))continue;
		if(entry->expire_ms<=now){
			d->cache_bytes-=entry->length;
			entry_free(entry);
			if(d->ncache)d->ncache--;
			continue;
		}
		if(entry->length>capacity)return ENOSPC;
		memcpy(out,entry->packet,entry->length);
		(void)dns_wire_age(out,entry->length,now-entry->stored_ms);
		entry->last_ms=now;
		d->hits++;
		*length=entry->length;
		return 0;
	}
	d->misses++;
	return ENOENT;
}

int dnsd_cache_store(dnsd*d,const char*name,uint16_t type,uint16_t class_,
	uint64_t scope,uint64_t generation,const uint8_t*packet,size_t length,
	uint64_t now){
	uint8_t*copy;
	uint32_t ttl;
	bool negative;
	size_t max_entries=d->max_entries?:DNSD_CACHE_ENTRIES;
	size_t max_bytes=d->max_bytes?:DNSD_CACHE_BYTES;
	dnsd_cache_entry*entry=NULL;
	if(length>DNSD_CACHE_PACKET)return E2BIG;
	if(dns_wire_ttl(packet,length,&negative,&ttl)||!ttl)return ENODATA;
	ttl=MIN(ttl,(uint32_t)MIN(d->max_ttl,UINT32_MAX));
	if(negative)ttl=MIN(ttl,(uint32_t)MIN(d->max_negative_ttl,UINT32_MAX));
	if(!ttl)return ENODATA;
	if(!(copy=malloc(length)))return ENOMEM;
	memcpy(copy,packet,length);
	(void)dns_wire_limit(copy,length,ttl);
	(void)negative;
	expire(d,now);
	if(length>max_bytes){
		free(copy);
		return ENOSPC;
	}
	if(d->ncache>=max_entries||d->cache_bytes+length>max_bytes){
		entry=oldest_used(d);
		if(!entry){free(copy);return ENOSPC;}
		d->cache_bytes-=entry->length;
		entry_free(entry);
		if(d->ncache)d->ncache--;
	}else for(size_t i=0;i<ARRAY_SIZE(d->cache);i++)
		if(!d->cache[i].used){entry=&d->cache[i];break;}
	if(!entry){free(copy);return ENOSPC;}
	entry->packet=copy;
	copy=NULL;
	strlcpy(entry->name,name,sizeof(entry->name));
	entry->type=type;entry->class_=class_;entry->scope=scope;
	entry->generation=generation;entry->stored_ms=now;
	entry->last_ms=now;entry->ttl=ttl;entry->length=length;
	entry->expire_ms=now+(uint64_t)ttl*1000U;
	entry->used=true;
	d->ncache++;d->cache_bytes+=length;
	free(copy);
	return 0;
}

size_t dnsd_cache_flush(dnsd*d,const char*name,const char*link){
	size_t removed=0;
	for(size_t i=0;i<ARRAY_SIZE(d->cache);i++){
		dnsd_cache_entry*entry=&d->cache[i];
		if(!entry->used)continue;
		if(name&&*name&&!dns_wire_name_equal(entry->name,name))continue;
		(void)link;
		d->cache_bytes-=entry->length;
		entry_free(entry);
		d->ncache--;
		removed++;
	}
	return removed;
}

void dnsd_cache_clear(dnsd*d){
	for(size_t i=0;i<ARRAY_SIZE(d->cache);i++)if(d->cache[i].used)
		entry_free(&d->cache[i]);
	d->ncache=0;d->cache_bytes=0;
}
