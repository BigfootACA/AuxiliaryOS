/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"
#include <kernel/mm/filemap.h>

struct external_mapping{
	page*blocks[2];
	struct address_space mapping;
	mm_struct*mm;
	size_t size;
	bool map_locked;
	mutex close_lock;
	mutex sb_lock;
	bool close_takes_sb;
	volatile bool close_entered;
};

static int external_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag access){
	struct external_mapping*storage=fo->private;
	(void)access;
	might_sleep();
	if(storage->mm&&spinlock_locked(&storage->mm->lock))
		storage->map_locked=true;
	if(offset<0||(size_t)offset>=storage->size||
		length>storage->size-(size_t)offset||length>PAGE_SIZE)return EINVAL;
	*address=(uintptr_t)page_to_virt(storage->blocks[offset/(4*PAGE_SIZE)])+offset%(4*PAGE_SIZE);
	return 0;
}

static int external_size(file*fo,size_t*size){
	struct external_mapping*storage=fo->private;
	might_sleep();
	*size=storage->size;
	return 0;
}

static int external_close(file*fo){
	struct external_mapping*storage=fo->private;
	if(storage){
		storage->close_entered=true;
		if(storage->close_takes_sb)mutex_lock(&storage->sb_lock);
		mutex_lock(&storage->close_lock);
	}
	might_sleep();
	if(storage){
		mutex_unlock(&storage->close_lock);
		if(storage->close_takes_sb)mutex_unlock(&storage->sb_lock);
	}
	return 0;
}

static bool external_mapping_match(const file*fo,const void*data){
	return fo==data;
}

static const file_operations external_ops={
	.map=external_map,.get_size=external_size,.close=external_close,
	.map_external=true,
};

struct sized_mapping{
	page*page;
};

static int sized_size(file*fo,size_t*size);

static int sized_map(file*fo,uintptr_t*address,off_t offset,size_t length,
	file_flag access){
	struct sized_mapping*storage=fo->private;
	size_t size;
	int r=sized_size(fo,&size);
	(void)access;
	if(r||offset<0||(size_t)offset>=size||length>size-(size_t)offset)
		return r?:EINVAL;
	*address=(uintptr_t)page_to_virt(storage->page)+(size_t)offset;
	return 0;
}

void test_external_file_mapping(void){
	struct external_mapping storage={0};
	file*fo=NULL;
	mm_struct*mm=NULL;
	uintn_t base=0x3e000000;
	const size_t offsets[]={0,4*PAGE_SIZE-1,4*PAGE_SIZE,8*PAGE_SIZE-1};
	uint8_t value=0x6b,copy=0;
	uint8_t*nofault=NULL;
	bool nofault_locked=false;
	unsigned warnings=might_sleep_warning_count();
	mutex_init(&storage.close_lock,"external-map-close");
	for(size_t i=0;i<2;i++){
		storage.blocks[i]=alloc_pages(2);
		if(!storage.blocks[i])goto out;
		memset(page_to_virt(storage.blocks[i]),0,4*PAGE_SIZE);
	}
	fo=file_new();
	mm=mm_new();
	if(!fo||!mm)goto out;
	fo->type=FILE_CHAR,fo->flags=FILE_RW,fo->ops=&external_ops,fo->private=&storage;
	storage.size=8*PAGE_SIZE;
	storage.mm=mm;
	((uint8_t*)page_to_virt(storage.blocks[0]))[0]=0x31;
	((uint8_t*)page_to_virt(storage.blocks[0]))[PAGE_SIZE]=0x32;
	check(!mm_map_area(mm,base,8*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0),
		"map externally owned higher-order storage");
	check(!mm_fault_in_user(mm,base,false)&&
		!mm_fault_in_user(mm,base+PAGE_SIZE,false),
		"populate two PFNMAP pages before nofault capture");
	nofault=malloc(2*PAGE_SIZE);
	mm_nofault_test_set_lock_probe(&nofault_locked);
	check(nofault&&!
		mm_copy_from_user_nofault(mm,nofault,base,2*PAGE_SIZE)&&
		nofault[0]==0x31&&nofault[PAGE_SIZE]==0x32&&nofault_locked,
		"capture two PFNMAP pages while retaining mm->lock");
	mm_nofault_test_set_lock_probe(NULL);
	for(size_t i=0;i<ARRAYLEN(offsets);i++){
		size_t offset=offsets[i];
		uint8_t*source=page_to_virt(storage.blocks[offset/(4*PAGE_SIZE)])+offset%(4*PAGE_SIZE);
		check(!mm_copy_to_user(mm,base+offset,&value,1)&&*source==value,
			"external mapping shares heads, tails and allocation boundaries");
		*source=0x92;
		check(!mm_copy_from_user(mm,&copy,base+offset,1)&&copy==0x92,
			"external mapping reads the owner's storage");
	}
	{
		size_t offset=8*PAGE_SIZE-2;
		uint8_t*source=(uint8_t*)page_to_virt(storage.blocks[1])+4*PAGE_SIZE-2;
		uint8_t partial=0;
		*source=0x93;
		storage.size=offset+1;
		check(!mm_copy_from_user(mm,&partial,base+offset,1)&&partial==0x93&&
			!mm_copy_from_user_nofault(mm,&partial,base+offset,1)&&partial==0x93,
			"clamp normal and nofault PFNMAP copies to the partial EOF page");
	}
	check(!mm_unmap_area(mm,base,8*PAGE_SIZE),"unmap external storage");
	check(!storage.map_locked,
		"external shared mapping backend runs without mm->lock");
	check(might_sleep_warning_count()==warnings,
		"blocking external map and size callbacks run outside mm->lock");
	for(size_t i=0;i<2;i++)
		check(page_ref_read(storage.blocks[i])==1&&page_ref_read(storage.blocks[i]+3)==0,
			"external unmap preserves the allocation's original references");
out:
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	free(nofault);
	for(size_t i=0;i<2;i++)if(storage.blocks[i])free_pages(storage.blocks[i],2);
}

static int sized_size(file*fo,size_t*size){
	(void)fo;
	might_sleep();
	*size=PAGE_SIZE;
	return 0;
}

/* FAT and ext4 shared mappings must fault through the page cache without
 * sizing the backend while mm->lock is held. */
void test_shared_backend_size_sleep(void){
	static const file_operations ops={
		.map=sized_map,.get_size=sized_size,
	};
	struct sized_mapping storage={0};
	file*fo=file_new();
	mm_struct*mm=mm_new();
	uintn_t base=0x3d000000;
	uint8_t copy=0;
	unsigned warnings=might_sleep_warning_count();
	if(!(storage.page=alloc_page())||!fo||!mm)goto out;
	memset(page_to_virt(storage.page),0x37,PAGE_SIZE);
	fo->private=&storage;
	fo->type=FILE_NORMAL,fo->flags=FILE_RW,fo->ops=&ops;
	check(!mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0),
		"map a size-checking filesystem file shared and writable");
	check(!mm_copy_from_user(mm,&copy,base,1)&&copy==0x37,
		"fault the writable shared mapping through its backend");
	check(might_sleep_warning_count()==warnings,
		"shared FAT/ext4-style size and map callbacks run outside mm->lock");
out:
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	if(storage.page)free_page(storage.page);
}

struct user_access_race{
	mm_struct*mm;
	uintn_t address;
	uint8_t value;
};

static int user_access_race_worker(void*arg){
	struct user_access_race*r=arg;
	return mm_copy_from_user(r->mm,&r->value,r->address,1);
}

void test_user_access_unmap_race(void){
	struct external_mapping storage={0};
	struct user_access_race race={0};
	completion entered=completion_initiator("user-access-unlocked");
	completion release=completion_initiator("user-access-release");
	completion map_entered=completion_initiator("user-page-map");
	completion map_release=completion_initiator("user-page-map-release");
	file*fo=NULL;
	file*map_file=NULL;
	mm_struct*mm=NULL;
	task*worker=NULL;
	task*map_worker=NULL;
	page*old_block=NULL,*replacement=NULL;
	int worker_code=0;
	int map_code=0;
	uintn_t base=0x3e200000;
	unsigned warnings=might_sleep_warning_count();
	mutex_init(&storage.close_lock,"external-map-close-race");
	if(!(storage.blocks[0]=alloc_pages(1))||!(fo=file_new())||!(mm=mm_new())){
		check(false,"create the user-access unmap race fixture");
		goto out;
	}
	filemap_init(&storage.mapping,NULL,PAGE_SIZE);
	memset(page_to_virt(storage.blocks[0]),0x42,PAGE_SIZE);
	fo->type=FILE_CHAR,fo->flags=FILE_RW,fo->ops=&external_ops;
	fo->f_mapping=&storage.mapping;
	fo->private=&storage;
	race.mm=mm,race.address=base;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)!=0){
		check(false,"map the user-access unmap race fixture");
		goto out;
	}
	mm_user_access_test_set_hooks(&entered,&release);
	worker=task_create_kernel_ex("user-access-unmap",user_access_race_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		check(false,"start the user-access unmap worker");
		goto out;
	}
	check(!selftest_completion_wait(&entered,"kernel access drops mm lock",
		__FILE__,__LINE__),"pause kernel access after prepare_user_access unlock");
	check(!mm_unmap_area(mm,base,PAGE_SIZE),
		"unmap a VMA while kernel access is between lock phases");
	file_unref(fo);
	fo=NULL;
	check(!mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),
		"replace the raced file VMA with anonymous storage");
	complete(&release);
	mm_user_access_test_set_hooks(NULL,NULL);
	check(!task_join(worker,&worker_code)&&worker_code==ENOTSUP,
		"kernel access fails cleanly after the raced unmap");
	worker=NULL;
	storage.size=PAGE_SIZE;
	map_file=file_new();
	if(!map_file){
		check(false,"create the raced PFNMAP file mapping");
		goto out;
	}
	map_file->type=FILE_CHAR,map_file->flags=FILE_RW,
		map_file->ops=&external_ops,map_file->f_mapping=&storage.mapping,
		map_file->private=&storage;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,
		map_file,0)!=0||mm_fault_in_user(mm,base,false)!=0){
		check(false,"map the raced PFNMAP file mapping");
		goto out;
	}
	mm_user_page_test_set_map_hooks(&map_entered,&map_release);
	map_worker=task_create_kernel_ex("user-page-unmap",user_access_race_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!map_worker||task_start(map_worker)!=0){
		check(false,"start the user-page unmap worker");
		goto out;
	}
	check(!selftest_completion_wait(&map_entered,"file map drops mm lock",
		__FILE__,__LINE__),"pause after mapping a PFNMAP page");
	old_block=storage.blocks[0];
	replacement=alloc_pages(1);
	if(replacement){
		memset(page_to_virt(replacement),0,2*PAGE_SIZE);
		((uint8_t*)page_to_virt(replacement))[0]=0x73;
		storage.blocks[0]=replacement;
		check(mm_invalidate_file_mappings(external_mapping_match,map_file)==1,
			"invalidate the raced external file PTE");
		mm_user_page_test_set_map_hooks(NULL,NULL);
		check(!mm_fault_in_user(mm,base,false),
			"refault the external mapping after invalidation");
	}else check(false,"allocate the replacement external page");
	complete(&map_release);
	mm_user_page_test_set_map_hooks(NULL,NULL);
	check(!task_join(map_worker,&map_code)&&!map_code&&race.value==0x73&&
		might_sleep_warning_count()==warnings,
		"raced file mapping uses the live PTE after refault");
	map_worker=NULL;
	check(!mm_unmap_area(mm,base,PAGE_SIZE),
		"unmap the PFNMAP VMA after the source race");
	file_unref(map_file);
	map_file=NULL;
out:
	mm_user_access_test_set_hooks(NULL,NULL);
	mm_user_page_test_set_map_hooks(NULL,NULL);
	if(worker){
		complete(&release);
		if(worker->state!=TASK_NEW)task_join(worker,NULL);
		else task_free(worker);
	}
	if(map_worker){
		complete(&map_release);
		if(map_worker->state!=TASK_NEW)task_join(map_worker,NULL);
		else task_free(map_worker);
	}
	if(mm)mm_unref(mm);
	if(map_file)file_unref(map_file);
	if(fo)file_unref(fo);
	if(storage.blocks[0])free_pages(storage.blocks[0],1);
	if(old_block&&old_block!=storage.blocks[0])free_pages(old_block,1);
}

struct truncate_unmap_race{
	mm_struct*mm;
	struct address_space*mapping;
	struct external_mapping*storage;
	uintn_t address;
	int unmap_result;
	int truncate_result;
	bool consumer_acquired;
	bool consumer_done;
	completion sb_entered;
	completion consumer_go;
};

static int truncate_unmap_worker(void*arg){
	struct truncate_unmap_race*r=arg;
	r->unmap_result=mm_unmap_area(r->mm,r->address,PAGE_SIZE);
	return r->unmap_result;
}

static int truncate_mapping_worker(void*arg){
	struct truncate_unmap_race*r=arg;
	r->truncate_result=filemap_truncate(r->mapping,0);
	return r->truncate_result;
}

static int truncate_mm_consumer(void*arg){
	struct truncate_unmap_race*r=arg;
	mutex_lock(&r->storage->sb_lock);
	complete(&r->sb_entered);
	(void)wait_for_completion_uninterruptible(&r->consumer_go);
	for(unsigned i=0;i<256;i++){
		if(!spinlock_trylock(&r->mm->lock)){
			r->consumer_acquired=true;
			spinlock_unlock(&r->mm->lock);
			break;
		}
		task_yield();
	}
	r->consumer_done=true;
	mutex_unlock(&r->storage->sb_lock);
	return r->consumer_acquired?0:EAGAIN;
}

void test_truncate_unmap_close_race(void){
	struct external_mapping storage={0};
	struct truncate_unmap_race race={0};
	file*fo=NULL;
	mm_struct*mm=NULL;
	task*unmap_task=NULL,*truncate_task=NULL,*consumer_task=NULL;
	uintn_t base=0x3e240000;
	bool close_seen=false,truncate_done=false,close_held=false;
	mutex_init(&storage.close_lock,"truncate-unmap-close");
	mutex_init(&storage.sb_lock,"truncate-unmap-sb");
	if(!(storage.blocks[0]=alloc_pages(1))||!(fo=file_new())||!(mm=mm_new())){
		check(false,"create the truncate-munmap race fixture");
		goto out;
	}
	memset(page_to_virt(storage.blocks[0]),0x55,PAGE_SIZE);
	storage.size=PAGE_SIZE;
	storage.close_takes_sb=true;
	filemap_init(&storage.mapping,NULL,PAGE_SIZE);
	fo->type=FILE_CHAR,fo->flags=FILE_RW,fo->ops=&external_ops;
	fo->f_mapping=&storage.mapping;
	fo->private=&storage;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)!=0||
		mm_fault_in_user(mm,base,false)!=0){
		check(false,"map the truncate-munmap race fixture");
		goto out;
	}
	race.mm=mm,race.mapping=&storage.mapping,race.storage=&storage,
		race.address=base;
	completion_init(&race.sb_entered,"truncate-unmap-sb-entered");
	completion_init(&race.consumer_go,"truncate-unmap-consumer-go");
	/* Leave only the VMA reference, so its deferred drop reaches close. */
	file_unref(fo);
	fo=NULL;
	mutex_lock(&storage.close_lock);
	close_held=true;
	consumer_task=task_create_kernel_ex("truncate-mm-consumer",
		truncate_mm_consumer,&race,TASK_PRIORITY_DEFAULT,false);
	if(!consumer_task||task_start(consumer_task)!=0){
		check(false,"start the truncate mm-lock consumer");
		goto release;
	}
	check(!selftest_completion_wait(&race.sb_entered,
		"truncate consumer takes the superblock lock",__FILE__,__LINE__),
		"start the truncate consumer before munmap");
	unmap_task=task_create_kernel_ex("truncate-unmap",truncate_unmap_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!unmap_task||task_start(unmap_task)!=0){
		check(false,"start the munmap half of the truncate race");
		goto release;
	}
	for(unsigned i=0;i<256&&!storage.close_entered;i++)task_yield();
	close_seen=storage.close_entered;
	truncate_task=task_create_kernel_ex("truncate-mapping",truncate_mapping_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!truncate_task||task_start(truncate_task)!=0){
		check(false,"start the truncate half of the truncate race");
		goto release;
	}
	for(unsigned i=0;i<256&&!truncate_done;i++){
		truncate_done=race.truncate_result==0;
		if(!truncate_done)task_yield();
	}
	complete(&race.consumer_go);
	if(consumer_task){
		int consumer_result=-1;
		(void)task_join(consumer_task,&consumer_result);
		consumer_task=NULL;
		check(!consumer_result&&race.consumer_done&&race.consumer_acquired,
			"superblock consumer acquires mm lock while munmap close waits");
	}
	check(close_seen&&truncate_done,
		"truncate completes while munmap close is blocked");
release:
	mutex_unlock(&storage.close_lock);
	close_held=false;
	if(unmap_task){
		(void)task_join(unmap_task,NULL);
		unmap_task=NULL;
	}
	if(truncate_task){
		(void)task_join(truncate_task,NULL);
		truncate_task=NULL;
	}
out:
	if(close_held)mutex_unlock(&storage.close_lock);
	if(consumer_task){
		complete(&race.consumer_go);
		if(consumer_task->state!=TASK_NEW)(void)task_join(consumer_task,NULL);
		else task_free(consumer_task);
	}
	if(unmap_task){
		if(unmap_task->state!=TASK_NEW)(void)task_join(unmap_task,NULL);
		else task_free(unmap_task);
	}
	if(truncate_task){
		if(truncate_task->state!=TASK_NEW)(void)task_join(truncate_task,NULL);
		else task_free(truncate_task);
	}
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	if(storage.blocks[0])free_pages(storage.blocks[0],1);
}

struct nofault_file_race{
	mm_struct*mm;
	uintn_t address;
	uint8_t*data;
	int result;
};

static int nofault_file_worker(void*arg){
	struct nofault_file_race*r=arg;
	r->result=mm_copy_from_user_nofault(r->mm,r->data,r->address,2*PAGE_SIZE);
	return r->result;
}

void test_nofault_file_map_race(void){
	struct external_mapping storage={0};
	struct nofault_file_race race={0};
	completion entered=completion_initiator("nofault-file-map");
	completion release=completion_initiator("nofault-file-release");
	file*fo=NULL;
	mm_struct*mm=NULL;
	task*worker=NULL;
	page*old_block=NULL,*replacement=NULL;
	uintn_t base=0x3e260000;
	mutex_init(&storage.close_lock,"nofault-file-close");
	if(!(race.data=malloc(2*PAGE_SIZE))||!(storage.blocks[0]=alloc_pages(2))||
		!(fo=file_new())||!(mm=mm_new())){
		check(false,"create the nofault file-map race fixture");
		goto out;
	}
	memset(page_to_virt(storage.blocks[0]),0x41,4*PAGE_SIZE);
	memset((uint8_t*)page_to_virt(storage.blocks[0])+PAGE_SIZE,0x42,PAGE_SIZE);
	storage.size=2*PAGE_SIZE;
	filemap_init(&storage.mapping,NULL,storage.size);
	fo->type=FILE_CHAR,fo->flags=FILE_RW,fo->ops=&external_ops;
	fo->f_mapping=&storage.mapping;
	fo->private=&storage;
	if(mm_map_area(mm,base,2*PAGE_SIZE,VM_READ,VM_SHARED,fo,0)!=0||
		mm_fault_in_user(mm,base,false)!=0||
		mm_fault_in_user(mm,base+PAGE_SIZE,false)!=0){
		check(false,"map the nofault file-map race fixture");
		goto out;
	}
	race.mm=mm,race.address=base;
	mm_nofault_test_set_map_hooks(&entered,&release);
	worker=task_create_kernel_ex("nofault-file-map",nofault_file_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		check(false,"start the nofault file-map worker");
		goto out;
	}
	check(!selftest_completion_wait(&entered,"nofault map drops mm lock",
		__FILE__,__LINE__),"pause the nofault file-map source");
	replacement=alloc_pages(2);
	if(replacement){
		memset(page_to_virt(replacement),0x73,4*PAGE_SIZE);
		memset((uint8_t*)page_to_virt(replacement)+PAGE_SIZE,0x42,PAGE_SIZE);
		old_block=storage.blocks[0];
		storage.blocks[0]=replacement;
		check(mm_invalidate_file_mappings(external_mapping_match,fo)==1,
			"invalidate the nofault file PTEs");
		check(!mm_fault_in_user(mm,base,false)&&
			!mm_fault_in_user(mm,base+PAGE_SIZE,false),
			"refault both nofault file pages");
	}else check(false,"allocate the nofault replacement page");
	complete(&release);
	mm_nofault_test_set_map_hooks(NULL,NULL);
	if(worker){
		check(!task_join(worker,NULL)&&race.result==EAGAIN,
			"nofault rejects a replaced source instead of copying stale data");
		worker=NULL;
	}
	memset(race.data,0,sizeof(race.data));
	check(!mm_copy_from_user_nofault(mm,race.data,base,2*PAGE_SIZE)&&
		race.data[0]==0x73&&race.data[PAGE_SIZE]==0x42,
		"nofault copies the refaulted file pages");
out:
	mm_nofault_test_set_map_hooks(NULL,NULL);
	if(worker){
		complete(&release);
		if(worker->state!=TASK_NEW)(void)task_join(worker,NULL);
		else task_free(worker);
	}
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	if(storage.blocks[0])free_pages(storage.blocks[0],2);
	if(old_block)free_pages(old_block,2);
	free(race.data);
}
