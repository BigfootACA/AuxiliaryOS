/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"efi-block-fixture.h"
#include"../../uefi/providers/provider-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/storage/block-registry.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<efi/protocols/partition_info.h>
#include<crc.h>

#define EFI_FIXTURE_PARTITION_START 32U
#define EFI_FIXTURE_PARTITION_BLOCKS 64U
#define EFI_FIXTURE_SCRATCH_LBA 8U
#define EFI_FIXTURE_GPT_ENTRIES 16U
#define EFI_FIXTURE_BLOCK_MAJOR 246U

typedef enum efi_fixture_mbr_type{
	EFI_FIXTURE_MBR_SYSTEM=0xEF,
	EFI_FIXTURE_MBR_PROTECTIVE=0xEE,
}efi_fixture_mbr_type;

typedef struct cdecl_attr(packed) efi_fixture_gpt_header{
	uint8_t signature[8];
	uint32_t revision;
	uint32_t size;
	uint32_t header_crc;
	uint32_t reserved;
	uint64_t current_lba;
	uint64_t backup_lba;
	uint64_t first_usable;
	uint64_t last_usable;
	efi_guid disk_guid;
	uint64_t entries_lba;
	uint32_t entries;
	uint32_t entry_size;
	uint32_t entries_crc;
}efi_fixture_gpt_header;

static const efi_guid marker_guid=EFI_BLOCK_FIXTURE_PROTOCOL_GUID;
static const efi_guid esp_guid={0xc12a7328,0xf81f,0x11d2,{0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b}};
static const efi_guid disk_guid={0x88b0c439,0x435a,0x4d1a,{0xa7,0x1f,0x01,0xaa,0xc9,0x38,0x01,0x81}};
static const efi_guid partition_guid={0x9129032c,0xffc0,0x441b,{0x80,0x11,0x91,0x93,0x31,0xa3,0x48,0xf0}};
static const efi_block_fixture_backend_slot slot_backends[BLOCK_FIXTURE_COUNT]={
	EFI_BLOCK_FIXTURE_512,
	EFI_BLOCK_FIXTURE_512,
	EFI_BLOCK_FIXTURE_4096,
	EFI_BLOCK_FIXTURE_4096,
	EFI_BLOCK_FIXTURE_READONLY,
	EFI_BLOCK_FIXTURE_CLAIMED,
};

static int gate_wait(efi_block_fixture_backend*backend,bio_op operation,sector_t sector){
	int r=0;
	task*current=task_current();
	spinlock_lock(&backend->lock);
	if(backend->gate_armed&&backend->delay_op==operation&&
		(!backend->gate_sector_valid||backend->gate_sector==sector)&&
		(!backend->gate_owner||(current&&current->arg==backend->gate_owner))){
		backend->gate_armed=false;
		backend->gate_entered=true;
		backend->gate_waiting=true;
		wait_queue_wake_all(&backend->gate_wait);
		while(!backend->gate_released){
			if((r=wait_queue_wait_guarded(&backend->gate_wait,&backend->lock)))break;
		}
		backend->gate_waiting=false;
		wait_queue_wake_all(&backend->gate_wait);
	}
	spinlock_unlock(&backend->lock);
	return r;
}

static int memory_submit(gendisk*disk,bio*request){
	efi_block_fixture_backend*backend=disk?disk->private:NULL;
	if(!backend||!backend->data||!request)return EINVAL;
	if(request->op!=BIO_READ&&request->op!=BIO_WRITE)return EINVAL;
	if(request->sector>UINT64_MAX/BLOCK_SECTOR_SIZE)return EOVERFLOW;
	uint64_t offset=request->sector*BLOCK_SECTOR_SIZE;
	if(offset>backend->bytes||request->bytes>backend->bytes-offset)return EIO;
	spinlock_lock(&backend->lock);
	bool fail=request->sector<=backend->failure_sector&&backend->failure_sector-request->sector<request->bytes/BLOCK_SECTOR_SIZE;
	if(request->op==BIO_WRITE){
		fail&=backend->fail_write;
		if(fail)backend->fail_write=false;
	}else{
		fail&=backend->fail_read;
		if(fail)backend->fail_read=false;
	}
	spinlock_unlock(&backend->lock);
	if(fail)return EIO;
	int r=gate_wait(backend,request->op,request->sector);
	if(r)return r;
	for(size_t i=0;i<request->vec_count;i++){
		bio_vec*vector=&request->vecs[i];
		if(request->op==BIO_WRITE)memcpy(backend->data+offset,vector->data,vector->len);
		else memcpy(vector->data,backend->data+offset,vector->len);
		offset+=vector->len;
	}
	spinlock_lock(&backend->lock);
	if(request->op==BIO_WRITE){
		backend->counters.writes++;
		backend->counters.largest_write=MAX(backend->counters.largest_write,request->bytes);
	}else{
		backend->counters.reads++;
		backend->counters.largest_read=MAX(backend->counters.largest_read,request->bytes);
		if(request->sector<ARRAY_SIZE(backend->sector_reads))
			backend->sector_reads[request->sector]++;
	}
	spinlock_unlock(&backend->lock);
	bio_endio(request,0);
	return 0;
}

static int memory_flush(gendisk*disk){
	efi_block_fixture_backend*backend=disk?disk->private:NULL;
	if(!backend||!backend->data)return EINVAL;
	int r=gate_wait(backend,BIO_FLUSH,0);
	if(r)return r;
	spinlock_lock(&backend->lock);
	backend->counters.flushes++;
	spinlock_unlock(&backend->lock);
	return 0;
}

static int memory_reset(gendisk*disk,bool extended){
	efi_block_fixture_backend*backend=disk?disk->private:NULL;
	if(!backend||!backend->data)return EINVAL;
	int r=gate_wait(backend,BIO_RESET,0);
	if(r)return r;
	if(extended&&backend->disk.capacity!=backend->bytes/BLOCK_SECTOR_SIZE)return EIO;
	spinlock_lock(&backend->lock);
	backend->counters.resets++;
	if(extended)backend->counters.extended_resets++;
	bool notify=backend->notify_on_reset;
	spinlock_unlock(&backend->lock);
	if(notify)blk_disk_notify_policy_change(&backend->disk);
	return 0;
}

static const block_device_operations memory_ops={
	.submit=memory_submit,
	.flush=memory_flush,
	.reset=memory_reset,
};

static void mbr_seed(efi_block_fixture_backend*backend,bool protective){
	efi_mbr_partition_record entry={
		.type=protective?EFI_FIXTURE_MBR_PROTECTIVE:EFI_FIXTURE_MBR_SYSTEM,
		.start_lba=protective?1:EFI_FIXTURE_PARTITION_START,
		.size_lba=protective?EFI_FIXTURE_DISK_BLOCKS-1:EFI_FIXTURE_PARTITION_BLOCKS,
	};
	uint32_t signature=0xEF1B10C5U;
	memcpy(backend->data+440,&signature,sizeof(signature));
	memcpy(backend->data+446,&entry,sizeof(entry));
	backend->data[510]=0x55;
	backend->data[511]=0xAA;
}

static void gpt_seed(efi_block_fixture_backend*backend){
	unsigned block=backend->disk.logical_block_size;
	mbr_seed(backend,true);
	efi_gpt_partition_entry*entries=(void*)(backend->data+2*block);
	entries[0]=(efi_gpt_partition_entry){
		.type_guid=esp_guid,
		.unique_guid=partition_guid,
		.start_lba=EFI_FIXTURE_PARTITION_START,
		.end_lba=EFI_FIXTURE_PARTITION_START+EFI_FIXTURE_PARTITION_BLOCKS-1,
		.name=L"efi-block-esp",
	};
	efi_fixture_gpt_header header={
		.signature={'E','F','I',' ','P','A','R','T'},
		.revision=0x00010000U,
		.size=sizeof(header),
		.current_lba=1,
		.backup_lba=EFI_FIXTURE_DISK_BLOCKS-1,
		.first_usable=3,
		.last_usable=EFI_FIXTURE_DISK_BLOCKS-3,
		.disk_guid=disk_guid,
		.entries_lba=2,
		.entries=EFI_FIXTURE_GPT_ENTRIES,
		.entry_size=sizeof(*entries),
		.entries_crc=crc32(entries,EFI_FIXTURE_GPT_ENTRIES*sizeof(*entries)),
	};
	header.header_crc=crc32(&header,sizeof(header));
	memcpy(backend->data+block,&header,sizeof(header));
	memcpy(backend->data+(EFI_FIXTURE_DISK_BLOCKS-2)*block,entries,block);
	header.current_lba=EFI_FIXTURE_DISK_BLOCKS-1;
	header.backup_lba=1;
	header.entries_lba=EFI_FIXTURE_DISK_BLOCKS-2;
	header.header_crc=0;
	header.header_crc=crc32(&header,sizeof(header));
	memcpy(backend->data+(EFI_FIXTURE_DISK_BLOCKS-1)*block,&header,sizeof(header));
}

static int backend_create(efi_block_fixture*fixture,efi_block_fixture_backend_slot slot){
	static const char*names[]={"efi-block-512","efi-block-4096","efi-block-ro","efi-block-claimed"};
	efi_block_fixture_backend*backend=&fixture->backends[slot];
	unsigned block=slot==EFI_BLOCK_FIXTURE_4096?4096:512;
	spinlock_init(&backend->lock);
	backend->gate_wait=(wait_queue)wait_queue_initiator("efi-block-fixture-gate");
	backend->initialized=true;
	backend->bytes=(size_t)block*EFI_FIXTURE_DISK_BLOCKS;
	if(!(backend->data=zalloc(backend->bytes)))return ENOMEM;
	blk_queue_init(&backend->queue);
	strlcpy(backend->disk.name,names[slot],sizeof(backend->disk.name));
	backend->disk.dev=makedev(EFI_FIXTURE_BLOCK_MAJOR,(unsigned)slot*16);
	backend->disk.capacity=backend->bytes/BLOCK_SECTOR_SIZE;
	backend->disk.logical_block_size=block;
	backend->disk.physical_block_size=block;
	backend->disk.io_align=slot==EFI_BLOCK_FIXTURE_4096?16:1;
	backend->disk.read_only=slot==EFI_BLOCK_FIXTURE_READONLY;
	backend->disk.queue=&backend->queue;
	backend->disk.ops=&memory_ops;
	backend->disk.private=backend;
	if(slot==EFI_BLOCK_FIXTURE_512)mbr_seed(backend,false);
	else if(slot==EFI_BLOCK_FIXTURE_4096)gpt_seed(backend);
	return add_disk(&backend->disk);
}

int efi_block_fixture_create(efi_block_fixture*fixture){
	if(!fixture)return EINVAL;
	memset(fixture,0,sizeof(*fixture));
	_Static_assert(sizeof(efi_fixture_gpt_header)==92,"fixture GPT header ABI");
	_Static_assert(sizeof(efi_gpt_partition_entry)==128,"fixture GPT entry ABI");
	int r=0;
	for(efi_block_fixture_backend_slot slot=EFI_BLOCK_FIXTURE_512;slot<EFI_BLOCK_FIXTURE_BACKEND_COUNT;slot++)
		if((r=backend_create(fixture,slot)))goto failed;
	fixture->disks[BLOCK_PARENT_512]=&fixture->backends[EFI_BLOCK_FIXTURE_512].disk;
	fixture->disks[BLOCK_PARTITION_512]=fixture->disks[BLOCK_PARENT_512]->partitions[0];
	fixture->disks[BLOCK_PARENT_4096]=&fixture->backends[EFI_BLOCK_FIXTURE_4096].disk;
	fixture->disks[BLOCK_PARTITION_4096]=fixture->disks[BLOCK_PARENT_4096]->partitions[0];
	fixture->disks[BLOCK_READONLY]=&fixture->backends[EFI_BLOCK_FIXTURE_READONLY].disk;
	fixture->disks[BLOCK_MOUNTED]=&fixture->backends[EFI_BLOCK_FIXTURE_CLAIMED].disk;
	if(!fixture->disks[BLOCK_PARTITION_512]||!fixture->disks[BLOCK_PARTITION_4096]){
		r=ENOENT;
		goto failed;
	}
	/* A real whole-disk block claim exercises the mounted-media raw-write policy. */
	if((r=blk_claim(fixture->disks[BLOCK_MOUNTED],fixture)))goto failed;
	fixture->claimed=true;
	return 0;
failed:
	(void)efi_block_fixture_destroy(fixture);
	return r;
}

efi_status efi_block_fixture_markers_install(efi_block_fixture*fixture,efi_domain*domain){
	if(!fixture||!domain||fixture->marker_domain)return EFI_INVALID_PARAMETER;
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_FIXTURE_COUNT;slot++){
		gendisk*disk=fixture->disks[slot];
		if(!disk||!disk->registered||!disk->registry_registered)return EFI_INVALID_PARAMETER;
	}
	if(efi_providers_refresh(domain))return EFI_DEVICE_ERROR;
	_Static_assert(sizeof(block_fixture_marker)*BLOCK_FIXTURE_COUNT<=PAGE_SIZE,"fixture marker page capacity");
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&fixture->marker_page);
	if(status!=EFI_SUCCESS)return status;
	fixture->marker_domain=efi_domain_ref(domain);
	block_fixture_marker*markers=(void*)mm_phys_to_virt(fixture->marker_page);
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_FIXTURE_COUNT;slot++){
		gendisk*disk=fixture->disks[slot];
		void*path=NULL;
		size_t size=0;
		status=efi_provider_device(domain,EFI_PROVIDER_DEVICE_BLOCK,disk->registry_id,&fixture->handles[slot],&path,&size);
		free(path);
		if(status!=EFI_SUCCESS)goto failed;
		markers[slot]=(block_fixture_marker){
			.signature=EFI_BLOCK_FIXTURE_SIGNATURE,
			.slot=slot,
			.block_size=disk->logical_block_size,
			.block_count=disk->capacity/(disk->logical_block_size/BLOCK_SECTOR_SIZE),
			.scratch_lba=EFI_FIXTURE_SCRATCH_LBA,
			.scratch_blocks=EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS,
			.partition_start_lba=disk->partition.start_lba,
			.partition_number=disk->partition.number,
		};
		if(disk->parent){
			block_fixture_slot parent=slot==BLOCK_PARTITION_512?BLOCK_PARENT_512:BLOCK_PARENT_4096;
			markers[slot].parent=(efi_handle)fixture->handles[parent];
		}
		uintn_t interface=fixture->marker_page+slot*sizeof(*markers);
		status=efi_protocol_install(domain,&fixture->handles[slot],&marker_guid,interface,false);
		if(status!=EFI_SUCCESS)goto failed;
		fixture->installed[slot]=true;
	}
	return EFI_SUCCESS;
failed:
	(void)efi_block_fixture_markers_remove(fixture,domain);
	return status;
}

efi_status efi_block_fixture_markers_remove(efi_block_fixture*fixture,efi_domain*domain){
	if(!fixture||!domain||fixture->marker_domain!=domain)return EFI_INVALID_PARAMETER;
	for(block_fixture_slot slot=BLOCK_PARENT_512;slot<BLOCK_FIXTURE_COUNT;slot++)if(fixture->installed[slot]){
		uintn_t interface=fixture->marker_page+slot*sizeof(block_fixture_marker);
		efi_status status=efi_protocol_modify(domain,fixture->handles[slot],&marker_guid,interface,0,true);
		if(status!=EFI_SUCCESS)return status;
		fixture->installed[slot]=false;
	}
	efi_status status=efi_domain_free_owned(domain,fixture->marker_page,1);
	if(status!=EFI_SUCCESS)return status;
	fixture->marker_page=0;
	fixture->marker_domain=NULL;
	efi_domain_unref(domain);
	return EFI_SUCCESS;
}

static efi_block_fixture_backend*slot_backend(efi_block_fixture*fixture,block_fixture_slot slot){
	if(!fixture||slot<BLOCK_PARENT_512||slot>=BLOCK_FIXTURE_COUNT)return NULL;
	efi_block_fixture_backend*backend=&fixture->backends[slot_backends[slot]];
	if(!backend->initialized||!backend->data)return NULL;
	return backend;
}

static int gate_arm(
	efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation,
	bool sector_valid,sector_t sector,void*owner
){
	efi_block_fixture_backend*backend=slot_backend(fixture,slot);
	if(!backend)return EINVAL;
	if(operation!=BIO_READ&&operation!=BIO_WRITE&&operation!=BIO_FLUSH&&operation!=BIO_RESET)return EINVAL;
	if(sector_valid&&sector>=EFI_FIXTURE_DISK_BLOCKS)return EINVAL;
	spinlock_lock(&backend->lock);
	if(backend->gate_armed||backend->gate_waiting){
		spinlock_unlock(&backend->lock);
		return EBUSY;
	}
	backend->delay_op=operation;
	backend->gate_sector=sector;
	backend->gate_sector_valid=sector_valid;
	/* Match only the target Runtime's efi-media worker; its start argument
	 * is the block state, while filesystem probes run in discovery tasks. */
	backend->gate_owner=owner;
	backend->gate_armed=true;
	backend->gate_entered=false;
	backend->gate_released=false;
	spinlock_unlock(&backend->lock);
	return 0;
}

int efi_block_fixture_gate_arm(efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation){
	return gate_arm(fixture,slot,operation,false,0,NULL);
}

int efi_block_fixture_gate_arm_sector(
	efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation,sector_t sector
){
	return gate_arm(fixture,slot,operation,true,sector,NULL);
}

int efi_block_fixture_gate_arm_owner(
	efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation,void*owner
){
	return gate_arm(fixture,slot,operation,false,0,owner);
}

bool efi_block_fixture_gate_entered(efi_block_fixture*fixture,block_fixture_slot slot){
	efi_block_fixture_backend*backend=slot_backend(fixture,slot);
	if(!backend)return false;
	spinlock_lock(&backend->lock);
	bool entered=backend->gate_entered;
	spinlock_unlock(&backend->lock);
	return entered;
}

void efi_block_fixture_gate_release(efi_block_fixture*fixture,block_fixture_slot slot){
	efi_block_fixture_backend*backend=slot_backend(fixture,slot);
	if(!backend)return;
	spinlock_lock(&backend->lock);
	backend->gate_released=true;
	backend->gate_armed=false;
	backend->gate_sector_valid=false;
	backend->gate_owner=NULL;
	wait_queue_wake_all(&backend->gate_wait);
	spinlock_unlock(&backend->lock);
}

int efi_block_fixture_counts(efi_block_fixture*fixture,block_fixture_slot slot,efi_block_fixture_counters*counts){
	efi_block_fixture_backend*backend=slot_backend(fixture,slot);
	if(!backend||!counts)return EINVAL;
	spinlock_lock(&backend->lock);
	*counts=backend->counters;
	spinlock_unlock(&backend->lock);
	return 0;
}

int efi_block_fixture_sector_reads(
	efi_block_fixture*fixture,block_fixture_slot slot,sector_t sector,unsigned*reads
){
	efi_block_fixture_backend*backend=slot_backend(fixture,slot);
	if(!backend||!reads||sector>=EFI_FIXTURE_DISK_BLOCKS)return EINVAL;
	spinlock_lock(&backend->lock);
	*reads=backend->sector_reads[sector];
	spinlock_unlock(&backend->lock);
	return 0;
}

int efi_block_fixture_destroy(efi_block_fixture*fixture){
	if(!fixture)return EINVAL;
	if(fixture->marker_domain)return EBUSY;
	if(fixture->claimed){
		blk_release(&fixture->backends[EFI_BLOCK_FIXTURE_CLAIMED].disk,fixture);
		fixture->claimed=false;
	}
	for(efi_block_fixture_backend_slot slot=EFI_BLOCK_FIXTURE_512;slot<EFI_BLOCK_FIXTURE_BACKEND_COUNT;slot++){
		efi_block_fixture_backend*backend=&fixture->backends[slot];
		if(!backend->initialized)continue;
		spinlock_lock(&backend->lock);
		backend->gate_released=true;
		backend->gate_armed=false;
		wait_queue_wake_all(&backend->gate_wait);
		spinlock_unlock(&backend->lock);
		if(backend->disk.registered||backend->disk.registry_registered){
			int r;
			{
				selftest_wait _do_wait=selftest_wait_begin("loop exit when r!=EBUSY",__FILE__,__LINE__);
				do{
					r=del_disk(&backend->disk);
					if(r!=EBUSY)break;
					task_msleep(1);
				}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
			}
			if(r)return r;
		}
		free(backend->data);
		backend->data=NULL;
		backend->initialized=false;
		for(block_fixture_slot device=BLOCK_PARENT_512;device<BLOCK_FIXTURE_COUNT;device++)
			if(slot_backends[device]==slot)fixture->disks[device]=NULL;
	}
	memset(fixture->disks,0,sizeof(fixture->disks));
	return 0;
}
