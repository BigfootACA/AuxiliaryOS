/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"

struct external_mapping{
	page*blocks[2];
	mm_struct*mm;
	bool map_locked;
};

static int external_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag access){
	struct external_mapping*storage=fo->private;
	(void)access;
	might_sleep();
	if(storage->mm&&spinlock_locked(&storage->mm->lock))
		storage->map_locked=true;
	if(offset<0||(size_t)offset>=8*PAGE_SIZE||length>PAGE_SIZE) return EINVAL;
	*address=(uintptr_t)page_to_virt(storage->blocks[offset/(4*PAGE_SIZE)])+offset%(4*PAGE_SIZE);
	return 0;
}

static int external_size(file*fo,size_t*size){
	(void)fo;
	might_sleep();
	*size=8*PAGE_SIZE;
	return 0;
}

static const file_operations external_ops={
	.map=external_map,.get_size=external_size,.map_external=true,
};

void test_external_file_mapping(void){
	struct external_mapping storage={0};
	file*fo=NULL;
	mm_struct*mm=NULL;
	uintn_t base=0x3e000000;
	const size_t offsets[]={0,4*PAGE_SIZE-1,4*PAGE_SIZE,8*PAGE_SIZE-1};
	uint8_t value=0x6b,copy=0;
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
	storage.mm=mm;
	check(!mm_map_area(mm,base,8*PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0),
		"map externally owned higher-order storage");
	for(size_t i=0;i<ARRAYLEN(offsets);i++){
		size_t offset=offsets[i];
		uint8_t*source=page_to_virt(storage.blocks[offset/(4*PAGE_SIZE)])+offset%(4*PAGE_SIZE);
		check(!mm_copy_to_user(mm,base+offset,&value,1)&&*source==value,
			"external mapping shares heads, tails and allocation boundaries");
		*source=0x92;
		check(!mm_copy_from_user(mm,&copy,base+offset,1)&&copy==0x92,
			"external mapping reads the owner's storage");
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
	for(size_t i=0;i<2;i++)if(storage.blocks[i])free_pages(storage.blocks[i],2);
}

static int sized_size(file*fo,size_t*size){
	(void)fo;
	might_sleep();
	*size=PAGE_SIZE;
	return 0;
}

static int sized_read(file*fo,void*buffer,size_t length,size_t*done,off_t*position){
	off_t offset=file_io_offset(fo,position);
	if(offset<0||(uint64_t)offset>=PAGE_SIZE)return EIO;
	*done=MIN(length,PAGE_SIZE-(size_t)offset);
	memset(buffer,0x37,*done);
	file_io_advance(fo,position,*done);
	return 0;
}

/* FAT and ext4 shared mappings must fault through the page cache without
 * sizing the backend while mm->lock is held. */
void test_shared_unmappable_file_sleep(void){
	static const file_operations ops={
		.read=sized_read,.get_size=sized_size,.positional_io=true,
	};
	file*fo=file_new();
	mm_struct*mm=mm_new();
	uint8_t copy=0;
	unsigned warnings=might_sleep_warning_count();
	if(!fo||!mm)goto out;
	fo->type=FILE_NORMAL,fo->flags=FILE_READ,fo->ops=&ops;
	check(!mm_map_area(mm,0x3d000000,PAGE_SIZE,VM_READ,VM_SHARED,fo,0),
		"map an unmappable filesystem file shared");
	(void)mm_copy_from_user(mm,&copy,0x3d000000,1);
	check(might_sleep_warning_count()==warnings,
		"shared FAT/ext4-style fault never sizes under mm->lock");
out:
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
}
