/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "shmem-uncached-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>

static unsigned passed,failed;

static bool check(bool valid,const char*name){
	if(valid)passed++;
	else failed++,log_error("FAIL: %s",name);
	return valid;
}

static bool uncached(mmu_table*root,uintn_t address){
	uint8_t level;
	table_desc*entry=root?mmu_lookup_map_in(root,address,&level):mmu_lookup_map(address,&level);
	return entry&&entry->valid&&level==3&&entry->block.mair_index==MAIR_INDEX_NON_CACHE;
}

static void backing_lifetime(void){
	const size_t size=1440U*2560U*4U,count=size/PAGE_SIZE;
	page**pages=calloc(count,sizeof(*pages));
	page*block=alloc_pages_flags(10,0);
	uint8_t level=0,after=0;
	uintn_t linear=block?(uintn_t)page_to_virt(block):0;
	table_desc*entry=block?mmu_lookup_map(linear,&level):NULL;
	uint64_t descriptor=entry?entry->value:0;
	bool valid=pages&&block&&entry,stable=true,released=true;
	size_t before=mm_page_free_count();
	if(block)free_pages(block,10);
	for(unsigned cycle=0;cycle<4&&valid;cycle++){
		file*memory=NULL;
		shmem_kmapping*mapping=NULL;
		void*data=NULL;
		valid=!shmem_file_create_uncached("dma-lifetime",size,FILE_READ|FILE_WRITE,&memory)&&
			!shmem_kmap(memory,0,size,true,&mapping,&data);
		for(size_t i=0;i<count&&valid;i++){
			uintptr_t address=0;
			valid=!file_map(memory,&address,i*PAGE_SIZE,PAGE_SIZE,FILE_READ);
			pages[i]=valid?phys_to_page(mm_virt_to_phys(address)):NULL;
			valid=valid&&pages[i]&&page_ref_read(pages[i])==2;
		}
		entry=mmu_lookup_map(linear,&after);
		stable=stable&&entry&&after==level&&entry->value==descriptor;
		file_unref(memory);
		for(size_t i=0;i<count&&valid;i++)valid=page_ref_read(pages[i])==1;
		if(valid)((uint8_t*)data)[size-1]=0xa5;
		shmem_kunmap(mapping);
		for(size_t i=0;i<count&&valid;i++)released=released&&page_ref_read(pages[i])==0;
	}
	check(valid&&released,"frame-sized uncached backing releases every page after its last kernel view");
	check(valid&&stable,"uncached aliases preserve the allocator's direct-map block descriptors");
	block=alloc_pages_flags(10,0);
	check(valid&&block,"frame-sized uncached allocation cycles preserve order-10 allocation");
	log_info("uncached lifetime: free pages %"FMT_S" -> %"FMT_S,before,mm_page_free_count());
	if(block)free_pages(block,10);
	free(pages);
}

static int shmem_uncached_selftest(void){
	file*memory=NULL,*view=NULL,*forward=NULL;
	shmem_kmapping*mapping=NULL;
	mm_struct*mm=NULL,*clone=NULL;
	uint8_t*data=NULL,byte=0;
	uint64_t inner=0;
	uintptr_t direct=0;
	unsigned seals=0;
	const uintn_t address=0x18000000U;
	int error;
	passed=failed=0;
	if(!check(!shmem_file_create_uncached("dma-test",2*PAGE_SIZE+17,FILE_READ|FILE_WRITE,&memory),
		"create fixed uncached shared backing"))goto out;
	check(shmem_file_is(memory)&&file_mapping_uncached(memory)&&
		!shmem_get_seals(memory,&seals)&&(seals&(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW))==
		(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW),"uncached backing has immutable size and ordinary SHM identity");
	check(file_truncate(memory,PAGE_SIZE)==EPERM&&file_truncate(memory,3*PAGE_SIZE)==EPERM,
		"uncached backing rejects resizing before aliases can diverge");
	if(!check(!shmem_kmap(memory,0,2*PAGE_SIZE+17,true,&mapping,(void**)&data),
		"create an uncached kernel view"))goto out;
	check(uncached(NULL,(uintn_t)data),"kernel view has normal noncacheable PTEs");
	check(data[0]==0&&data[2*PAGE_SIZE+16]==0,"uncached backing starts zero through its last byte");
	data[PAGE_SIZE+7]=0x59;
	check(!file_pread(memory,PAGE_SIZE+7,&byte,1)&&byte==0x59,
		"file reads use the same alias as kernel writes");
	byte=0xa3;
	check(!file_pwrite(memory,PAGE_SIZE+7,&byte,1)&&data[PAGE_SIZE+7]==0xa3,
		"file writes are visible through the kernel alias without cache maintenance");
	check(!file_map(memory,&direct,PAGE_SIZE,PAGE_SIZE,FILE_READ)&&
		uncached(NULL,direct),"direct file mapping preserves the memory type");
	if(!check(!ipcbus_shm_window(memory,PAGE_SIZE+5,PAGE_SIZE,true,&view,&inner)&&inner==5&&
		!ipcbus_shm_window(view,5,32,true,&forward,&inner)&&inner==5&&file_mapping_uncached(forward),
		"forwarded IPC windows retain the backing cache type"))goto out;
	mm=mm_new();
	if(!check(mm!=NULL,"create an address space for shared aliases"))goto out;
	file*files[]={memory,view,forward};
	for(unsigned i=0;i<ARRAY_SIZE(files);i++){
		uintn_t at=address+i*PAGE_SIZE;
		error=mm_map_area(mm,at,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,files[i],0);
		if(!error)error=mm_populate_page(mm,mm_find_area(mm,at),at);
		check(!error&&uncached(mm->root,at),"shared user alias has noncacheable PTEs through IPC views");
	}
	byte=0x6d;
	check(!mm_copy_to_user(mm,address+PAGE_SIZE+7,&byte,1)&&data[PAGE_SIZE+7]==byte,
		"kernel user copies avoid the allocator's cached alias");
	check(!mm_protect_area(mm,address+PAGE_SIZE,PAGE_SIZE,VM_READ)&&uncached(mm->root,address+PAGE_SIZE)&&
		!mm_protect_area(mm,address+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE)&&uncached(mm->root,address+PAGE_SIZE),
		"mprotect preserves noncacheable shared aliases");
	clone=mm_clone(mm);
	check(clone&&uncached(clone->root,address)&&uncached(clone->root,address+2*PAGE_SIZE),
		"fork preserves direct and forwarded shared memory types");
out:
	mm_unref(clone),mm_unref(mm);
	shmem_kunmap(mapping);
	file_unref(forward),file_unref(view),file_unref(memory);
	if(!failed)backing_lifetime();
	log_info("Uncached SHM self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(shmem_uncached,"shmem-uncached","Uncached shared CPU aliases and IPC views",shmem_uncached_selftest,SELFTEST_DEFAULT);
