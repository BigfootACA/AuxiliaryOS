/* SPDX-License-Identifier: GPL-2.0-only */
/* SMEM partition, SMP2P and SMSM state contract checks. */

#define TAG "qcom-smem-state-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/qcom/smem/qcom-smem.h"
#include"../../drivers/soc/qcom/smp2p/qcom-smp2p.h"
#include"../../drivers/soc/qcom/smsm/qcom-smsm.h"

#define TEST_SMEM_SIZE        UINT32_C(8192)
#define TEST_PARTITION_SIZE   UINT32_C(1024)
#define TEST_GLOBAL_OFFSET    UINT32_C(1024)
#define TEST_REMOTE_OFFSET    UINT32_C(2048)
#define TEST_PTABLE_OFFSET    (TEST_SMEM_SIZE-SMEM_TOC_SIZE)
#define TEST_ITEM             435U
#define TEST_CACHED_ITEM      436U
#define TEST_LAST_CACHED_ITEM 438U
#define TEST_FDT_SIZE         4096U

typedef struct smp2p_state_fixture{
	qcom_smp2p smp2p;
	smp2p_entry entry;
	uint8_t inbound[SMP2P_ITEM_SIZE];
	uint8_t outbound[SMP2P_ITEM_SIZE];
	uint32_t storage[TEST_FDT_SIZE/sizeof(uint32_t)];
	fdt tree;
	irq_chip chip;
	irq_domain*domain;
	unsigned irq;
	bool mapped;
}smp2p_state_fixture;

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good){
		passed++;
		return true;
	}
	failed++;
	log_error("FAIL: %s",message);
	return false;
}

static void partition_init(
	uint8_t*base,size_t size,uint16_t host0,uint16_t host1,
	size_t cacheline,size_t*uncached,size_t*cached
){
	smem_partition_header*header=(smem_partition_header*)base;
	memzero(base,size);
	memcpy(header->magic,"$PRT",4);
	smem_write_le16(header->host0,host0);
	smem_write_le16(header->host1,host1);
	smem_write_le32(header->size,(uint32_t)size);
	smem_write_le32(header->offset_free_uncached,sizeof(*header));
	smem_write_le32(header->offset_free_cached,(uint32_t)size);
	*uncached=sizeof(*header);
	*cached=size;
	(void)cacheline;
}

static int partition_add_uncached(
	uint8_t*base,size_t size,unsigned item,uint32_t value,size_t*cached
){
	smem_partition_header*header=(smem_partition_header*)base;
	smem_private_entry*entry;
	size_t position=smem_read_le32(header->offset_free_uncached);
	size_t allocation=sizeof(*entry)+sizeof(value);
	if(position>size||allocation>size-position||position+allocation>*cached)return ENOSPC;
	entry=(smem_private_entry*)(base+position);
	smem_write_le16(entry->canary,SMEM_PRIVATE_CANARY);
	smem_write_le16(entry->item,(uint16_t)item);
	smem_write_le32(entry->size,sizeof(value));
	smem_write_le16(entry->padding_data,0);
	smem_write_le16(entry->padding_header,0);
	smem_write_le32(entry->reserved,0);
	smem_write_le32(base+position+sizeof(*entry),value);
	smem_write_le32(header->offset_free_uncached,(uint32_t)(position+allocation));
	return 0;
}

static int partition_add_cached(
	uint8_t*base,size_t size,size_t cacheline,unsigned item,uint32_t value,
	size_t*cached
){
	smem_partition_header*header=(smem_partition_header*)base;
	smem_private_entry*entry;
	size_t stride=round_up(sizeof(*entry),cacheline);
	size_t position=smem_read_le32(header->offset_free_cached),data_offset;
	if(!cacheline||stride>size)return EOVERFLOW;
	if(position<stride+sizeof(value))return ENOSPC;
	position-=stride;
	data_offset=position-sizeof(value);
	if(data_offset<smem_read_le32(header->offset_free_uncached))return ENOSPC;
	entry=(smem_private_entry*)(base+position);
	smem_write_le16(entry->canary,SMEM_PRIVATE_CANARY);
	smem_write_le16(entry->item,(uint16_t)item);
	smem_write_le32(entry->size,sizeof(value));
	smem_write_le16(entry->padding_data,0);
	smem_write_le32(base+data_offset,value);
	smem_write_le32(header->offset_free_cached,(uint32_t)data_offset);
	*cached=data_offset;
	return 0;
}

static smem_ptable_entry*ptable_entry(uint8_t*buffer,unsigned index){
	return (smem_ptable_entry*)(buffer+TEST_PTABLE_OFFSET+
		sizeof(smem_ptable_header)+(size_t)index*sizeof(smem_ptable_entry));
}

static void ptable_init(uint8_t*buffer){
	smem_ptable_header*header=(smem_ptable_header*)(buffer+TEST_PTABLE_OFFSET);
	smem_ptable_entry*entry;
	memzero(buffer,TEST_SMEM_SIZE);
	memcpy(header->magic,"$TOC",4);
	smem_write_le32(header->version,1);
	smem_write_le32(header->num_entries,2);
	entry=ptable_entry(buffer,0);
	smem_write_le32(entry->offset,TEST_GLOBAL_OFFSET);
	smem_write_le32(entry->size,TEST_PARTITION_SIZE);
	smem_write_le16(entry->host0,SMEM_GLOBAL_HOST);
	smem_write_le16(entry->host1,SMEM_GLOBAL_HOST);
	smem_write_le32(entry->cacheline,64);
	entry=ptable_entry(buffer,1);
	smem_write_le32(entry->offset,TEST_REMOTE_OFFSET);
	smem_write_le32(entry->size,TEST_PARTITION_SIZE);
	smem_write_le16(entry->host0,SMEM_HOST_APPS);
	smem_write_le16(entry->host1,1);
	smem_write_le32(entry->cacheline,64);
}

static int v12_fixture(uint8_t*buffer,qcom_smem*smem,smem_region*region){
	size_t global_uncached,global_cached,remote_uncached,remote_cached;
	uint8_t*global=buffer+TEST_GLOBAL_OFFSET;
	uint8_t*remote=buffer+TEST_REMOTE_OFFSET;
	smem_info*info;
	int r;
	ptable_init(buffer);
	partition_init(global,TEST_PARTITION_SIZE,SMEM_GLOBAL_HOST,SMEM_GLOBAL_HOST,64,
		&global_uncached,&global_cached);
	partition_init(remote,TEST_PARTITION_SIZE,SMEM_HOST_APPS,1,64,
		&remote_uncached,&remote_cached);
	if((r=partition_add_uncached(global,TEST_PARTITION_SIZE,TEST_ITEM,0x11111111U,
		&global_cached))!=0)return r;
	if((r=partition_add_cached(global,TEST_PARTITION_SIZE,64,TEST_CACHED_ITEM,
		0x22222222U,&global_cached))!=0)return r;
	if((r=partition_add_cached(global,TEST_PARTITION_SIZE,64,TEST_LAST_CACHED_ITEM,
		0x55555555U,&global_cached))!=0)return r;
	if((r=partition_add_uncached(remote,TEST_PARTITION_SIZE,TEST_ITEM,0x33333333U,
		&remote_cached))!=0)return r;
	info=(smem_info*)(buffer+TEST_PTABLE_OFFSET+sizeof(smem_ptable_header)+
		2U*sizeof(smem_ptable_entry));
	memcpy(info->magic,"SIII",4);
	smem_write_le32(info->size,sizeof(*info));
	smem_write_le16(info->num_items,600);
	*region=(smem_region){
		.base=buffer,.size=TEST_SMEM_SIZE,.physical=UINT64_C(0x10000000),
	};
	memzero(smem,sizeof(*smem));
	smem->regions=region;
	smem->region_count=1;
	smem->region_capacity=1;
	smem->global_heap_size=TEST_SMEM_SIZE;
	smem->item_count=600;
	smem->ready=true;
	spinlock_init(&smem->allocation_lock);
	return smem_parse_ptable(smem);
}

static void smem_header_init(uint8_t*buffer,size_t size,unsigned item,uint32_t value){
	smem_header*header=(smem_header*)buffer;
	smem_global_entry*entry=&header->toc[item];
	memzero(buffer,size);
	smem_write_le32(header->available,(uint32_t)(size-9016U));
	smem_write_le32(header->free_offset,9016U);
	smem_write_le32(entry->allocated,1);
	smem_write_le32(entry->offset,9000U);
	smem_write_le32(entry->size,sizeof(value));
	smem_write_le32(entry->aux_base,0);
	smem_write_le32(buffer+9000U,value);
}

static bool install_smem(qcom_smem*smem,qcom_smem**old,int*old_error){
	spinlock_lock(&smem_registry_lock);
	if(smem_active){
		spinlock_unlock(&smem_registry_lock);
		return false;
	}
	*old=smem_active;
	*old_error=smem_unavailable;
	smem_active=smem;
	smem_unavailable=0;
	spinlock_unlock(&smem_registry_lock);
	return true;
}

static void restore_smem(qcom_smem*old,int old_error){
	spinlock_lock(&smem_registry_lock);
	smem_active=old;
	smem_unavailable=old_error;
	spinlock_unlock(&smem_registry_lock);
}

static void reset_parsed_smem(
	qcom_smem*parsed,const qcom_smem*source,smem_region*region,uint8_t*base
){
	*parsed=*source;
	parsed->regions=region;
	parsed->ptable=NULL;
	parsed->ptable_entries=0;
	memzero(&parsed->global_partition,sizeof(parsed->global_partition));
	memzero(parsed->partitions,sizeof(parsed->partitions));
	*region=(smem_region){
		.base=base,.size=TEST_SMEM_SIZE,.physical=UINT64_C(0x10000000),
	};
}

static int smem_cases(void){
	uint8_t*buffer,*legacy,*damaged;
	smem_region region,damaged_region,legacy_region;
	qcom_smem smem,*old=NULL,damaged_smem,legacy_smem;
	smem_partition_header*header;
	size_t length=0;
	void*pointer;
	uint32_t count=0;
	int old_error=0,r=0;

	buffer=malloc(TEST_SMEM_SIZE);
	legacy=malloc(16384);
	damaged=malloc(TEST_SMEM_SIZE);
	if(!check(buffer&&legacy&&damaged,"allocate synthetic SMEM regions")){
		r=ENOMEM;
		goto out;
	}

	check(smem_range_valid(100,100,0),"SMEM accepts an empty range at the end");
	check(!smem_range_valid(100,101,0),"SMEM rejects an offset past the end");
	check(!smem_range_valid(100,99,2),"SMEM rejects a length crossing the end");
	check(smem_range_valid(UINT32_MAX,UINT32_MAX,0),"SMEM range checks cannot overflow");

	spinlock_lock(&smem_registry_lock);
	pointer=smem_active;
	spinlock_unlock(&smem_registry_lock);
	if(!pointer){
		pointer=qcom_smem_get(QCOM_SMEM_HOST_ANY,TEST_ITEM,&length);
		check(!pointer&&errno==EPROBE_DEFER,
			"missing SMEM publication remains retryable");
	}

	if(!check(v12_fixture(buffer,&smem,&region)==0,"build a valid v12 partition table")){
		r=EIO;
		goto out;
	}
	check(smem.global_partition.base==buffer+TEST_GLOBAL_OFFSET,
		"v12 selects the global partition by host identity");
	check(smem.partitions[1].base==buffer+TEST_REMOTE_OFFSET,
		"v12 selects the APPS-to-remote partition");
	check(!smem_read_item_count(&smem,&count)&&count==600,
		"v12 reads the optional item-count descriptor");
	check(!smem_private_find(&smem.global_partition,TEST_ITEM,&pointer,&length)&&
		pointer==buffer+TEST_GLOBAL_OFFSET+sizeof(smem_partition_header)+
		sizeof(smem_private_entry)&&length==sizeof(uint32_t),
		"private lookup returns the uncached entry payload");
	check(!smem_private_find(&smem.global_partition,TEST_CACHED_ITEM,&pointer,&length)&&
		length==sizeof(uint32_t)&&smem_read_le32(pointer)==0x22222222U,
		"private lookup crosses from uncached into cached entries");
	check(!smem_private_find(&smem.global_partition,TEST_LAST_CACHED_ITEM,&pointer,&length)&&
		length==sizeof(uint32_t)&&smem_read_le32(pointer)==0x55555555U,
		"private lookup reaches the last cached entry, whose data ends the free space");
	check(smem_private_find(&smem.global_partition,437,NULL,NULL)==ENOENT,
		"an item missing from both lists is missing, not damage");
	if(!check(install_smem(&smem,&old,&old_error),"publish the synthetic v12 SMEM")){
		r=EIO;
		goto out;
	}
	pointer=qcom_smem_get(QCOM_SMEM_HOST_ANY,TEST_ITEM,&length);
	r=errno;
	check(pointer&&r==0&&length==sizeof(uint32_t)&&smem_read_le32(pointer)==0x11111111U,
		"host ANY resolves the global partition");
	pointer=qcom_smem_get(1,TEST_ITEM,&length);
	check(pointer&&length==sizeof(uint32_t)&&smem_read_le32(pointer)==0x33333333U,
		"an explicit remote host resolves its private partition");
	pointer=qcom_smem_get(2,TEST_ITEM,&length);
	check(pointer&&smem_read_le32(pointer)==0x11111111U,
		"a host without a private partition uses the global one");
	pointer=qcom_smem_get(QCOM_SMEM_HOST_ANY,437,&length);
	check(!pointer&&errno==ENOENT,"a missing private item is not a false success");
	restore_smem(old,old_error);

	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	smem_write_le32(ptable_entry(damaged,0)->cacheline,3);
	check(smem_parse_ptable(&damaged_smem)==EINVAL,
		"v12 rejects a non-power-of-two cache line");
	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	smem_write_le32(ptable_entry(damaged,1)->offset,TEST_GLOBAL_OFFSET+512);
	check(smem_parse_ptable(&damaged_smem)==EINVAL,
		"v12 rejects overlapping partitions");
	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	smem_write_le16(ptable_entry(damaged,0)->host0,SMEM_HOST_APPS);
	smem_write_le16(ptable_entry(damaged,0)->host1,1);
	header=(smem_partition_header*)(damaged+TEST_GLOBAL_OFFSET);
	smem_write_le16(header->host0,SMEM_HOST_APPS);
	smem_write_le16(header->host1,1);
	check(smem_parse_ptable(&damaged_smem)==EEXIST,
		"v12 rejects duplicate host identities");
	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	smem_write_le32(((smem_ptable_header*)(damaged+TEST_PTABLE_OFFSET))->version,2);
	check(smem_parse_ptable(&damaged_smem)==ENOTSUP,
		"v12 rejects an unknown table version");
	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	memcpy(damaged+TEST_PTABLE_OFFSET,"BAD!",4);
	check(smem_parse_ptable(&damaged_smem)==ENOENT,
		"SMEM without a partition table falls back to the legacy heap");
	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	check(smem_parse_ptable(&damaged_smem)==0,"restore a valid mutated table");
	smem_write_le16(((smem_private_entry*)(damaged+TEST_GLOBAL_OFFSET+
		sizeof(smem_partition_header)))->canary,0);
	check(smem_private_find(&damaged_smem.global_partition,TEST_ITEM,NULL,NULL)==EINVAL,
		"private lookup rejects a damaged entry without advancing");
	memcpy(damaged,buffer,TEST_SMEM_SIZE);
	reset_parsed_smem(&damaged_smem,&smem,&damaged_region,damaged);
	check(smem_parse_ptable(&damaged_smem)==0,"restore the uncached lookup fixture");
	header=(smem_partition_header*)(damaged+TEST_GLOBAL_OFFSET);
	smem_write_le32(header->offset_free_cached,TEST_PARTITION_SIZE);
	check(smem_private_find(&damaged_smem.global_partition,TEST_CACHED_ITEM,
		NULL,NULL)==ENOENT,"cached lookup stops at the cache boundary");

	smem_header_init(legacy,16384,TEST_ITEM,0x44444444U);
	memzero(&legacy_region,sizeof(legacy_region));
	legacy_region=(smem_region){
		.base=legacy,.size=16384,.physical=UINT64_C(0x20000000),
	};
	memzero(&legacy_smem,sizeof(legacy_smem));
	legacy_smem.regions=&legacy_region;
	legacy_smem.region_count=1;
	legacy_smem.region_capacity=1;
	legacy_smem.global_heap_size=16384;
	legacy_smem.item_count=512;
	legacy_smem.ready=true;
	spinlock_init(&legacy_smem.allocation_lock);
	if(!check(install_smem(&legacy_smem,&old,&old_error),"publish a legacy SMEM heap")){
		r=EIO;
		goto out;
	}
	pointer=qcom_smem_get(QCOM_SMEM_HOST_ANY,TEST_ITEM,&length);
	check(pointer&&length==sizeof(uint32_t)&&smem_read_le32(pointer)==0x44444444U,
		"host ANY reads the legacy global heap TOC");
	pointer=qcom_smem_get(QCOM_SMEM_HOST_ANY,511,&length);
	check(!pointer&&errno==ENXIO,"an unallocated legacy item is not a false success");
	pointer=qcom_smem_get(QCOM_SMEM_HOST_ANY,512,&length);
	check(!pointer&&errno==EINVAL,"an item beyond the published count is rejected");
	restore_smem(old,old_error);
out:
	free(buffer);
	free(legacy);
	free(damaged);
	return r;
}

static void smp2p_item_init(
	uint8_t*item,unsigned total,unsigned valid,unsigned version
){
	memzero(item,SMP2P_ITEM_SIZE);
	smp2p_write_le32(item+SMP2P_MAGIC_OFFSET,SMP2P_MAGIC);
	mmio_write8(item+SMP2P_VERSION_OFFSET,(uint8_t)version);
	smp2p_write_le24(item+SMP2P_FEATURES_OFFSET,SMP2P_ALL_FEATURES);
	smp2p_write_le16(item+SMP2P_LOCAL_PID_OFFSET,1);
	smp2p_write_le16(item+SMP2P_REMOTE_PID_OFFSET,SMP2P_APPS_PID);
	smp2p_write_le16(item+SMP2P_TOTAL_ENTRIES_OFFSET,(uint16_t)total);
	smp2p_write_le16(item+SMP2P_VALID_ENTRIES_OFFSET,(uint16_t)valid);
}

static void smp2p_item_name(uint8_t*item,unsigned index,const char*name){
	size_t length=strlen(name);
	if(length>SMP2P_ENTRY_NAME_SIZE)length=SMP2P_ENTRY_NAME_SIZE;
	memzero(item+SMP2P_ENTRY_OFFSET(index),SMP2P_ENTRY_NAME_SIZE);
	memcpy(item+SMP2P_ENTRY_OFFSET(index),name,length);
}

static void smp2p_outbound_name_case(bool duplicate){
	static const char wire_name[SMP2P_ENTRY_NAME_SIZE]="wlan_ep_power_s";
	uint8_t outbound[SMP2P_ITEM_SIZE];
	fdt tree=zalloc(TEST_FDT_SIZE);
	device dev={.id="smp2p-outbound-test",.of.fdt=&tree};
	qcom_smp2p smp2p={.dev=&dev,.out=outbound,.out_size=sizeof(outbound)};
	int node,r;

	if(!check(tree!=NULL,"allocate the SMP2P outbound DT"))return;
	r=fdt_create_empty_tree(tree,TEST_FDT_SIZE);
	dev.of.node=r?:fdt_add_subnode(tree,0,"smp2p");
	node=dev.of.node<0?dev.of.node:fdt_add_subnode(tree,dev.of.node,"wlan-out");
	if(node>=0)r=fdt_setprop_string(tree,node,"qcom,entry-name","wlan_ep_power_save");
	else r=node;
	if(!r)r=fdt_setprop_u32(tree,node,"#qcom,smem-state-cells",1);
	if(!r&&duplicate){
		node=fdt_add_subnode(tree,dev.of.node,"other-wlan-out");
		r=node<0?node:fdt_setprop_string(tree,node,"qcom,entry-name","wlan_ep_power_sync");
	}
	if(!check(!r,"build the SMP2P outbound provider nodes"))goto out;

	smp2p_item_init(outbound,SMP2P_MAX_ENTRIES,0,SMP2P_MAX_VERSION);
	r=smp2p_parse_entries(&smp2p);
	if(duplicate){
		check(r==EEXIST,"reject outbound DT names that collide on the wire");
		check(smp2p_read_le16(outbound+SMP2P_VALID_ENTRIES_OFFSET)==1,
			"a colliding name does not publish a second SMEM slot");
	}else if(check(!r,"accept an outbound DT name longer than the SMEM field")){
		check(smp2p.outbound_count==1&&smp2p.entries&&smp2p.entries->state,
			"the long outbound name registers its SMEM state provider");
		check(smp2p_read_le16(outbound+SMP2P_VALID_ENTRIES_OFFSET)==1&&
			!memcmp(outbound+SMP2P_ENTRY_OFFSET(0),wire_name,sizeof(wire_name)),
			"the long name publishes 15 bytes and a NUL in the SMEM slot");
	}
	smp2p_probe_cleanup(&smp2p);
out:
	free(tree);
}

static int smp2p_validate_cases(void){
	uint8_t item[SMP2P_ITEM_SIZE];
	qcom_smp2p smp2p={
		.in=item,.in_size=sizeof(item),.local_pid=SMP2P_APPS_PID,.remote_pid=1,
	};
	smp2p_item_init(item,SMP2P_MAX_ENTRIES,1,SMP2P_MAX_VERSION);
	smp2p_item_name(item,0,"stop");
	smp2p_write_le32(item+SMP2P_ENTRY_VALUE_OFFSET(0),0x5);
	check(smp2p_validate_in(&smp2p)==0,"a complete inbound SMP2P header is valid");
	smp2p.in_size=sizeof(item)-1;
	check(smp2p_validate_in(&smp2p)==EOVERFLOW,
		"the inbound entry table is bounded by the published item size");
	smp2p.in_size=sizeof(item);
	smp2p_item_init(item,1,1,SMP2P_MAX_VERSION);
	smp2p_item_name(item,0,"stop");
	smp2p_write_le32(item+SMP2P_ENTRY_VALUE_OFFSET(0),0x5);
	mmio_write8(item+SMP2P_VERSION_OFFSET,0);
	check(smp2p_validate_in(&smp2p)==EAGAIN,
		"an unpublished remote header is retryable");
	mmio_write8(item+SMP2P_VERSION_OFFSET,SMP2P_MAX_VERSION+1);
	check(smp2p_validate_in(&smp2p)==ENOTSUP,
		"an unknown SMP2P version is rejected");
	smp2p_item_init(item,1,1,SMP2P_MAX_VERSION);
	smp2p_write_le32(item+SMP2P_MAGIC_OFFSET,0);
	check(smp2p_validate_in(&smp2p)==EINVAL,"a bad SMP2P magic is rejected");
	smp2p_item_init(item,1,1,SMP2P_MAX_VERSION);
	smp2p_write_le16(item+SMP2P_REMOTE_PID_OFFSET,2);
	check(smp2p_validate_in(&smp2p)==EINVAL,"a mismatched remote PID is rejected");
	smp2p_item_init(item,0,0,SMP2P_MAX_VERSION);
	check(smp2p_validate_in(&smp2p)==EOVERFLOW,"an empty entry table is rejected");
	smp2p_item_init(item,SMP2P_MAX_ENTRIES+1,1,SMP2P_MAX_VERSION);
	check(smp2p_validate_in(&smp2p)==EOVERFLOW,"an oversized entry table is rejected");
	smp2p_item_init(item,1,2,SMP2P_MAX_VERSION);
	check(smp2p_validate_in(&smp2p)==EOVERFLOW,"valid entries cannot exceed total entries");
	smp2p_item_init(item,2,2,SMP2P_MAX_VERSION);
	smp2p_item_name(item,0,"state");
	smp2p_item_name(item,1,"state");
	check(smp2p_validate_in(&smp2p)==EEXIST,"duplicate remote entry names are rejected");
	return 0;
}

static int smp2p_fixture_init(smp2p_state_fixture*fixture){
	int node;
	fixture->tree=fixture->storage;
	if(fdt_create_empty_tree(fixture->tree,TEST_FDT_SIZE))return EIO;
	node=fdt_add_subnode(fixture->tree,0,"smp2p-state");
	if(node<0)return EIO;
	smp2p_item_init(fixture->inbound,1,1,SMP2P_MAX_VERSION);
	smp2p_item_name(fixture->inbound,0,"state");
	smp2p_write_le32(fixture->inbound+SMP2P_ENTRY_VALUE_OFFSET(0),0x0f);
	smp2p_item_init(fixture->outbound,SMP2P_MAX_ENTRIES,0,SMP2P_MAX_VERSION);
	fixture->smp2p=(qcom_smp2p){
		.in=fixture->inbound,.in_size=sizeof(fixture->inbound),
		.out=fixture->outbound,.out_size=sizeof(fixture->outbound),
		.local_pid=SMP2P_APPS_PID,.remote_pid=1,
	};
	fixture->entry=(smp2p_entry){
		.smp2p=&fixture->smp2p,.inbound=true,
		.value=fixture->inbound+SMP2P_ENTRY_VALUE_OFFSET(0),
	};
	memcpy(fixture->entry.name,"state",sizeof("state"));
	spinlock_init(&fixture->entry.lock);
	fixture->entry.irqchip=(irq_chip){
		.name="smp2p-state-test",
		.data=&fixture->entry,
		.enable=smp2p_irq_enable,
		.disable=smp2p_irq_disable,
		.set_type=smp2p_irq_set_type,
		.get_state=smp2p_irq_get_irqchip_state,
	};
	fixture->smp2p.entries=&fixture->entry;
	fixture->smp2p.inbound_count=1;
	fixture->domain=irq_domain_create("smp2p-state-test",fixture->tree,node,32,
		&fixture->entry.irqchip,&smp2p_irq_domain_ops,&fixture->entry,NULL,0);
	if(!fixture->domain)return errno?:ENOMEM;
	if(irq_domain_create_mapping(fixture->domain,2,IRQ_TYPE_EDGE_RISING,
		&fixture->irq))return EIO;
	fixture->mapped=true;
	return 0;
}

static int smp2p_fixture_cleanup(smp2p_state_fixture*fixture){
	int r=0;
	if(fixture->domain&&fixture->mapped)r=irq_domain_dispose_mappings(fixture->domain);
	if(!r&&fixture->domain)r=irq_domain_remove(fixture->domain);
	fixture->domain=NULL;
	return r;
}

static int smp2p_state_cases(void){
	smp2p_state_fixture*fixture=zalloc(sizeof(*fixture));
	irq_data bad={.hwirq=32};
	bool state=false;
	if(!check(fixture!=NULL,"allocate the SMP2P state fixture"))return ENOMEM;
	if(!check(smp2p_fixture_init(fixture)==0,"build a private SMP2P IRQ domain")){
		free(fixture);
		return EIO;
	}
	check(!irq_set_type(fixture->irq,IRQ_TYPE_EDGE_RISING)&&
		!irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_LINE_LEVEL,&state)&&state,
		"the IRQ API reports the raw asserted level");
	smp2p_write_le32(fixture->entry.value,0);
	check(!irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_LINE_LEVEL,&state)&&!state,
		"the IRQ API reports an unasserted line after a raw value change");
	smp2p_write_le32(fixture->entry.value,BIT(2));
	check(!irq_set_type(fixture->irq,IRQ_TYPE_EDGE_FALLING)&&
		!irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_LINE_LEVEL,&state)&&state,
		"line level is independent of the configured falling edge");
	state=true;
	check(irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_PENDING,&state)==EINVAL&&state,
		"unsupported IRQ chip states are rejected without changing the output");
	check(!irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_PUBLISHED,&state)&&state,
		"a published inbound entry is reported as published");
	fixture->entry.value=NULL;
	check(irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_LINE_LEVEL,&state)==ENODEV&&state,
		"an unpublished inbound entry is not reported as a low line");
	check(!irq_get_irqchip_state(fixture->irq,IRQCHIP_STATE_PUBLISHED,&state)&&!state,
		"but it is reported as not published, a separate question");
	fixture->entry.value=fixture->inbound+SMP2P_ENTRY_VALUE_OFFSET(0);
	bad.chip_data=&fixture->entry;
	check(smp2p_irq_get_irqchip_state(&bad,IRQCHIP_STATE_LINE_LEVEL,&state)==EINVAL,
		"an out-of-range SMP2P hardware bit is rejected");
	bad.hwirq=31;
	smp2p_write_le32(fixture->entry.value,0xa);
	for(unsigned bit=0;bit<4;bit++){
		bad.hwirq=bit;
		state=false;
		check(!smp2p_irq_get_irqchip_state(&bad,IRQCHIP_STATE_LINE_LEVEL,&state)&&
			state==!!(0xaU&BIT(bit)),
			"stop, fatal, ready and handover bits retain their raw levels");
	}
	check(smp2p_irq_get_irqchip_state(&bad,IRQCHIP_STATE_LINE_LEVEL,NULL)==EINVAL,
		"a missing SMP2P state output is rejected");
	check(!smp2p_fixture_cleanup(fixture),"dispose the SMP2P IRQ domain");
	free(fixture);
	return 0;
}

static int smp2p_ssr_cases(smp2p_state_fixture*fixture){
	smp2p_item_init(fixture->inbound,1,1,SMP2P_MAX_VERSION);
	smp2p_item_name(fixture->inbound,0,"state");
	smp2p_write_le32(fixture->inbound+SMP2P_ENTRY_VALUE_OFFSET(0),0xa);
	smp2p_write_le32(fixture->inbound+SMP2P_FLAGS_OFFSET,BIT(SMP2P_RESTART_DONE_BIT));
	smp2p_item_init(fixture->outbound,SMP2P_MAX_ENTRIES,0,SMP2P_MAX_VERSION);
	fixture->smp2p.negotiation_done=false;
	fixture->smp2p.ssr_ack=false;
	fixture->smp2p.ssr_ack_enabled=false;
	check(smp2p_parent_irq(0,&fixture->smp2p)&&fixture->smp2p.negotiation_done&&
		fixture->smp2p.ssr_ack_enabled&&fixture->smp2p.ssr_ack,
		"SMP2P negotiates SSR ACK and records restart completion");
	check(smp2p_read_le24(fixture->outbound+SMP2P_FEATURES_OFFSET)==SMP2P_FEATURE_SSR_ACK&&
		(smp2p_read_le32(fixture->outbound+SMP2P_FLAGS_OFFSET)&
		BIT(SMP2P_RESTART_ACK_BIT)),
		"SMP2P publishes the negotiated feature and restart ack bit");
	check(smp2p_parent_irq(0,&fixture->smp2p)&&fixture->smp2p.ssr_ack,
		"a repeated restart-done notification does not toggle the ack");
	smp2p_write_le32(fixture->inbound+SMP2P_FLAGS_OFFSET,0);
	check(smp2p_parent_irq(0,&fixture->smp2p)&&!fixture->smp2p.ssr_ack&&
		!(smp2p_read_le32(fixture->outbound+SMP2P_FLAGS_OFFSET)&
		BIT(SMP2P_RESTART_ACK_BIT)),
		"clearing restart-done clears the SMP2P ack");
	return 0;
}

static int smp2p_cases(void){
	smp2p_state_fixture*fixture=zalloc(sizeof(*fixture));
	int r;
	smp2p_validate_cases();
	if(!check(fixture!=NULL,"allocate the SMP2P SSR fixture"))return ENOMEM;
	if(!check(smp2p_fixture_init(fixture)==0,"build a private SMP2P SSR fixture")){
		free(fixture);
		return EIO;
	}
	r=smp2p_ssr_cases(fixture);
	if(!r)r=smp2p_fixture_cleanup(fixture);
	free(fixture);
	return r;
}

static int smsm_state_cases(void){
	uint32_t value=0xa;
	smsm_entry *entry=zalloc(sizeof(*entry));
	irq_data data={0};
	bool state=false;
	if(!check(entry!=NULL,"allocate the SMSM state entry"))return ENOMEM;
	entry->remote_state=(uint8_t*)&value;
	data.chip_data=entry;
	for(unsigned bit=0;bit<4;bit++){
		data.hwirq=bit;
		state=false;
		check(!smsm_irq_get_irqchip_state(&data,IRQCHIP_STATE_LINE_LEVEL,&state)&&
			state==!!(value&BIT(bit)),
			"SMSM stop, fatal, ready and handover bits retain their raw levels");
	}
	data.hwirq=31;
	check(!smsm_irq_get_irqchip_state(&data,IRQCHIP_STATE_LINE_LEVEL,&state),
		"SMSM reports the highest valid state bit");
	data.hwirq=32;
	check(smsm_irq_get_irqchip_state(&data,IRQCHIP_STATE_LINE_LEVEL,&state)==EINVAL,
		"an out-of-range SMSM state bit is rejected");
	data.hwirq=0;
	check(smsm_irq_get_irqchip_state(&data,IRQCHIP_STATE_MASKED,&state)==EINVAL,
		"SMSM rejects unsupported IRQ chip states");
	entry->remote_state=NULL;
	check(smsm_irq_get_irqchip_state(&data,IRQCHIP_STATE_LINE_LEVEL,&state)==ENODEV,
		"a missing SMSM remote state is not reported as a low line");
	free(entry);
	return 0;
}

static int qcom_smem_state_selftest(void){
	smp2p_outbound_name_case(false);
	smp2p_outbound_name_case(true);
	smp2p_state_cases();
	smp2p_cases();
	smsm_state_cases();
	smem_cases();
	log_info("Qualcomm SMEM state self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smem_state,"qcom-smem-state",
	"SMEM partition, SMP2P and SMSM state contracts",
	qcom_smem_state_selftest,SELFTEST_DEFAULT);
