/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"
#include <kernel/mm/filemap.h>

struct external_mapping{
	page*blocks[2];
	struct address_space mapping;
	mm_struct*mm;
	size_t size;
	bool map_locked;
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
	(void)fo;
	might_sleep();
	return 0;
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
};

static int user_access_race_worker(void*arg){
	struct user_access_race*r=arg;
	uint8_t value=0;
	return mm_copy_from_user(r->mm,&value,r->address,1);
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
	int worker_code=0;
	int map_code=0;
	uintn_t base=0x3e200000;
	unsigned warnings=might_sleep_warning_count();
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
	check(!mm_unmap_area(mm,base,PAGE_SIZE),
		"unmap the PFNMAP VMA while its file ref is temporary");
	file_unref(map_file);
	map_file=NULL;
	complete(&map_release);
	mm_user_page_test_set_map_hooks(NULL,NULL);
	check(!task_join(map_worker,&map_code)&&map_code!=0&&
		might_sleep_warning_count()==warnings,
		"raced file close never sleeps under mm->lock");
	map_worker=NULL;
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
}
