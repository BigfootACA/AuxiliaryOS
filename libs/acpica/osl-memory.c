/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<stdbool.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/debugging.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>

struct acpi_os_mapping{
	uint64_t physical;
	void*logical;
	size_t length;
	unsigned refs;
	struct acpi_os_mapping*next;
};

struct acpi_os_cache{
	size_t object_size;
};

static spinlock mapping_lock=spinlock_initiator;
static struct acpi_os_mapping*mappings;

void*AcpiOsAllocate(ACPI_SIZE size){
	if(!size||size>SIZE_MAX)return NULL;
	return malloc((size_t)size);
}

void*AcpiOsAllocateZeroed(ACPI_SIZE size){
	if(!size||size>SIZE_MAX)return NULL;
	return zalloc((size_t)size);
}

void AcpiOsFree(void*memory){
	free(memory);
}

void*AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS where,ACPI_SIZE length){
	struct acpi_os_mapping*entry;
	uint64_t start=(uint64_t)where&~(PAGE_SIZE-1ULL);
	uint64_t end;
	void*logical,*mapped;
	if(!length||where>UINT64_MAX-length)return NULL;
	end=round_up((uint64_t)where+length,PAGE_SIZE);
	if(start==end||end-start>SIZE_MAX)return NULL;
	spinlock_lock(&mapping_lock);
	for(entry=mappings;entry;entry=entry->next)
		if(entry->physical==start&&entry->length==end-start)break;
	if(entry){
		if(entry->refs==UINT_MAX)return NULL;
		entry->refs++;
		logical=(uint8_t*)entry->logical+((uint64_t)where-start);
		spinlock_unlock(&mapping_lock);
		return logical;
	}
	spinlock_unlock(&mapping_lock);
	/* AML tables contain naturally unaligned 64-bit fields. Use an
	 * owned vmalloc alias so teardown never unmaps the shared linear map. */
	if(mm_physical_managed(start,end-start))
		mapped=vmap_phys(start,end-start,MEM_KERNEL,
			(memory_map_flags){.num=MEM_FLAG_RW});
	else
		mapped=vmap_phys(start,end-start,MEM_RESERVED,
			(memory_map_flags){.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED});
	if(!mapped)return NULL;
	entry=zalloc(sizeof(*entry));
	if(!entry){
		vfree(mapped);
		return NULL;
	}
	entry->physical=start;
	entry->logical=mapped;
	entry->length=(size_t)(end-start);
	entry->refs=1;
	spinlock_lock(&mapping_lock);
	for(struct acpi_os_mapping*other=mappings;other;other=other->next){
		if(other->physical!=start||other->length!=entry->length)continue;
		if(other->refs==UINT_MAX){
			spinlock_unlock(&mapping_lock);
			vfree(mapped);
			free(entry);
			return NULL;
		}
		other->refs++;
		logical=(uint8_t*)other->logical+((uint64_t)where-start);
		spinlock_unlock(&mapping_lock);
		vfree(mapped);
		free(entry);
		return logical;
	}
	entry->next=mappings;
	mappings=entry;
	spinlock_unlock(&mapping_lock);
	return (uint8_t*)mapped+((uint64_t)where-start);
}

void AcpiOsUnmapMemory(void*logical,ACPI_SIZE length){
	struct acpi_os_mapping**link,*entry;
	uint8_t*address=logical;
	if(!logical||!length)return;
	spinlock_lock(&mapping_lock);
	for(link=&mappings;(entry=*link);link=&entry->next){
		uint8_t*base=entry->logical;
		if(address<base||(size_t)(address-base)>=entry->length||
			length>entry->length-(size_t)(address-base))continue;
		if(!entry->refs||--entry->refs)goto out;
		*link=entry->next;
		spinlock_unlock(&mapping_lock);
		vfree(entry->logical);
		free(entry);
		return;
	}
out:
	spinlock_unlock(&mapping_lock);
}

ACPI_STATUS AcpiOsGetPhysicalAddress(void*logical,ACPI_PHYSICAL_ADDRESS*physical){
	struct acpi_os_mapping*entry;
	uint8_t*address=logical;
	uintn_t result;
	if(!logical||!physical)return AE_BAD_PARAMETER;
	spinlock_lock(&mapping_lock);
	for(entry=mappings;entry;entry=entry->next){
		uint8_t*base=entry->logical;
		if(address<base||(size_t)(address-base)>=entry->length)continue;
		*physical=entry->physical+(address-base);
		spinlock_unlock(&mapping_lock);
		return AE_OK;
	}
	spinlock_unlock(&mapping_lock);
	result=mm_virt_to_phys((uintn_t)logical);
	if(result==(uintn_t)-1)return AE_BAD_ADDRESS;
	*physical=result;
	return AE_OK;
}

BOOLEAN AcpiOsReadable(void*pointer,ACPI_SIZE length){
	if(!pointer||!length||length>SIZE_MAX)return FALSE;
	return platform_valid_address((uintn_t)pointer,(size_t)length,R_OK);
}

BOOLEAN AcpiOsWritable(void*pointer,ACPI_SIZE length){
	if(!pointer||!length||length>SIZE_MAX)return FALSE;
	return platform_valid_address((uintn_t)pointer,(size_t)length,W_OK);
}

ACPI_STATUS AcpiOsCreateCache(char*name,UINT16 size,UINT16 depth,ACPI_CACHE_T**cache){
	struct acpi_os_cache*created;
	(void)name;
	(void)depth;
	if(!cache||!size)return AE_BAD_PARAMETER;
	*cache=NULL;
	if(!(created=zalloc(sizeof(*created))))return AE_NO_MEMORY;
	created->object_size=size;
	*cache=created;
	return AE_OK;
}

ACPI_STATUS AcpiOsDeleteCache(ACPI_CACHE_T*cache){
	free(cache);
	return AE_OK;
}

ACPI_STATUS AcpiOsPurgeCache(ACPI_CACHE_T*cache){
	(void)cache;
	return AE_OK;
}

void*AcpiOsAcquireObject(ACPI_CACHE_T*cache){
	if(!cache||!cache->object_size)return NULL;
	return zalloc(cache->object_size);
}

ACPI_STATUS AcpiOsReleaseObject(ACPI_CACHE_T*cache,void*object){
	if(!cache||!object)return AE_BAD_PARAMETER;
	free(object);
	return AE_OK;
}
