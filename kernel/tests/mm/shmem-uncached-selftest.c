/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "shmem-uncached-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/tlb.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>

static unsigned passed,failed;

#define SHMEM_EXEC_REUSE_SAMPLE_LIMIT 8192U

static uint64_t active_mair(void){
	uint64_t value;
	__asm__ volatile("mrs %0,mair_el1":"=r"(value));
	return value;
}

static bool check(bool valid,const char*name){
	if(valid)passed++;
	else failed++,log_error("FAIL: %s",name);
	return valid;
}

static bool uncached(mmu_table*root,uintn_t address){
	uint8_t level;
	table_desc*entry=root?mmu_lookup_map_in(root,address,&level):mmu_lookup_map(address,&level);
	uint64_t mair=active_mair();
	return entry&&entry->valid&&level==3&&entry->block.mair_index==MAIR_INDEX_NON_CACHE&&
		((mair>>(entry->block.mair_index*8U))&0xffU)==0x44;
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
		for(size_t i=0;i<count&&valid;i++)valid=page_ref_read(pages[i])==2;
		if(valid)((uint8_t*)data)[size-1]=0xa5;
		shmem_kunmap(mapping);
		for(size_t i=0;i<count&&valid;i++)released=released&&page_ref_read(pages[i])==0;
	}
	check(valid&&released,"frame-sized uncached backing releases every page after its last kernel view");
	check(valid&&stable,"uncached aliases preserve the allocator's direct-map block descriptors");
	block=alloc_pages_flags(10,0);
	check(valid&&block,"frame-sized uncached allocation cycles preserve order-10 allocation");
	log_debug("uncached lifetime: free pages %"FMT_S" -> %"FMT_S,before,mm_page_free_count());
	if(block)free_pages(block,10);
	free(pages);
}

static void retained_alias(void){
	file*memory=NULL;
	shmem_kmapping*mapping=NULL;
	void*data=NULL;
	page*p=NULL;
	bool pinned=false;
	bool valid=!shmem_file_create_uncached("dma-retained",PAGE_SIZE,FILE_READ|FILE_WRITE,&memory)&&
		!shmem_kmap(memory,0,PAGE_SIZE,true,&mapping,&data);
	if(valid){
		p=phys_to_page(mm_virt_to_phys((uintn_t)data));
		pinned=p&&page_ref_inc(p)>0;
		valid=pinned;
	}
	if(valid){
		((volatile uint8_t*)data)[17]=0x39;
		(void)((volatile uint8_t*)page_to_virt(p))[17];
		((volatile uint8_t*)data)[17]=0xb7;
		file_unref(memory);memory=NULL;
		check(page_ref_read(p)==3&&uncached(NULL,(uintn_t)data),
			"a delayed NC kernel view keeps the fixed backing and object pages alive");
		shmem_kunmap(mapping);mapping=NULL;
		check(page_ref_read(p)==1&&((volatile uint8_t*)page_to_virt(p))[17]==0xb7,
			"last NC view retires cached aliases even while a DMA pin retains the page");
		check(p->flags&PAGE_FLAG_UNCACHED,"retained DMA pages still require final-free cache retirement");
	}else check(false,"create an independently retained NC page and kernel view");
	shmem_kunmap(mapping);
	file_unref(memory);
	if(pinned&&page_ref_dec(p)==0)free_page(p);
}

static void executable_reuse(void){
	bool valid=true;
	unsigned completed=0;
	for(unsigned cycle=0;cycle<64&&valid;cycle++){
		file*memory=NULL;
		page**pages=NULL,*target=NULL,*buddy=NULL;
		void*code=NULL;
		const char*failure=NULL;
		size_t attempts=0,remaining=0,mapped=0;
		size_t sample_pages=mm_page_free_count();
		if(sample_pages>SHMEM_EXEC_REUSE_SAMPLE_LIMIT)
			sample_pages=SHMEM_EXEC_REUSE_SAMPLE_LIMIT;
		if(sample_pages<2){
			valid=false,failure="insufficient free pages for buddy sample";
		}else if(!(pages=calloc(sample_pages,sizeof(*pages))))
			valid=false,failure="allocate buddy page index";
		if(valid){
			int r=shmem_file_create_uncached("dma-exec",sample_pages*PAGE_SIZE,
				FILE_READ|FILE_WRITE,&memory);
			if(r)valid=false,failure="create uncached backing";
		}
		for(size_t i=0;i<sample_pages&&valid&&!target;i++){
			uintptr_t address=0;
			valid=!file_map(memory,&address,i*PAGE_SIZE,PAGE_SIZE,FILE_WRITE);
			if(!valid){failure="map uncached page";break;}
			memset((void*)address,0xa5,PAGE_SIZE);
			pages[i]=phys_to_page(mm_virt_to_phys(address));
			if(!pages[i]){valid=false,failure="translate uncached page";break;}
			mapped=i+1;
			for(size_t j=0;j<i;j++)if((page_to_pfn(pages[j])^1U)==page_to_pfn(pages[i])){
				if(page_ref_inc(pages[i])>0)target=pages[j],buddy=pages[i];
				else valid=false,failure="pin adjacent buddy page";
				break;
			}
		}
		if(valid&&!target){valid=false,failure="find adjacent buddy pages";}
		if(memory)file_unref(memory);
		free(pages);
		valid=valid&&target&&buddy;
		page*reused=NULL;
		if(valid)remaining=mm_page_free_count();
		while(valid&&remaining&&!reused){
			page*p=alloc_pages_flags(0,0);
			attempts++;
			remaining--;
			if(!p){valid=false;failure="allocate while searching for recycled page";break;}
			if(p==target)reused=p;
			else free_page(p);
		}
		if(valid&&!reused){valid=false;failure="recycle target before exhausting free pages";}
		if(valid&&(reused->flags&PAGE_FLAG_UNCACHED)){
			valid=false;
			failure="clear uncached state before reuse";
		}
		if(valid){
			uint32_t instructions[]={0x52800000U|((cycle+1U)<<5),0xd65f03c0U};
			memcpy(page_to_virt(reused),instructions,sizeof(instructions));
			cache_inv_ins(page_to_virt(reused),PAGE_SIZE);
			memory_map_flags flags={.num=MEM_FLAG_ROX};
			code=vmap_phys(page_to_phys(reused),PAGE_SIZE,MEM_KERNEL,flags);
			if(!code)failure="map recycled page executable";
			else if(((unsigned(*)(void))code)()!=cycle+1U)failure="execute recycled code generation";
			valid=code&&!failure;
			if(valid)completed++;
		}
		if(!valid)log_error(
			"NC-to-exec generation %u failed at %s after %zu mapped pages and %zu allocations",
			cycle,failure?failure:"unknown stage",mapped,attempts);
		if(code)vfree(code);
		if(reused)free_page(reused);
		if(buddy&&page_ref_dec(buddy)==0)free_page(buddy);
	}
	check(valid&&completed==64,"recycle the same NC physical page into executable code for 64 generations");
	log_debug("NC-to-exec same-page generations: %u",completed);
}

static void vmalloc_mapping_reuse(void){
	file*memory=NULL;
	page*cached=alloc_page(),*uncached_page=NULL;
	uintptr_t address=0;
	void*alias=NULL;
	uint32_t expected=0x86d14e2bU;
	bool pinned=false;
	if(!check(cached!=NULL,"allocate a cached remap page"))goto out;
	*(uint32_t*)page_to_virt(cached)=expected;
	cache_wb_data(page_to_virt(cached),sizeof(expected));
	if(!check(!shmem_file_create_uncached(
		"dma-tlb-reuse",PAGE_SIZE,FILE_READ|FILE_WRITE,&memory),
		"create an uncached backing for a TLB transition"))goto out;
	if(!check(!file_map(memory,&address,0,PAGE_SIZE,FILE_READ),
		"map the uncached backing through its external kernel alias"))goto out;
	uncached_page=phys_to_page(mm_virt_to_phys(address));
	if(!check(uncached_page&&uncached_page!=cached&&page_ref_inc(uncached_page)>0,
		"retain the old NC page while its kernel mapping is recycled"))goto out;
	pinned=true;
	arch_flush_tlb_page(address);
	check(*(uint32_t*)address==0,"read the old page through the NC alias before release");
	file_unref(memory);memory=NULL;
	alias=vmap_phys(page_to_phys(cached),PAGE_SIZE,MEM_KERNEL,
		(memory_map_flags){.num=MEM_FLAG_RW});
	if(!check(alias==(void*)address,
		"reuse the released NC virtual address for a different physical page"))goto out;
	check(*(uint32_t*)alias==expected,
		"the remapped kernel alias translates to its new physical page");
out:
	if(alias)vfree(alias);
	file_unref(memory);
	if(pinned&&page_ref_dec(uncached_page)==0)free_page(uncached_page);
	if(cached)free_page(cached);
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
	uint64_t mair=active_mair();
	unsigned attr=(mair>>(MAIR_INDEX_NON_CACHE*8U))&0xffU;
	check(attr==0x44,
		"active MAIR describes NC RAM as normal inner and outer noncacheable memory");
	log_debug("active MAIR=0x%"FMT_H64" NC AttrIndx=%u attribute=0x%x",mair,
		MAIR_INDEX_NON_CACHE,attr);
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
	uint64_t dczid;
	__asm__ volatile("mrs %0,dczid_el0":"=r"(dczid));
	size_t block=4U<<(dczid&15U);
	if(!(dczid&16U)&&block<=PAGE_SIZE){
		uint8_t*zero=(uint8_t*)round_up((uintn_t)data+PAGE_SIZE,block);
		memset(zero,0xa5,block);
		__asm__ volatile("dc zva,%0\n\tdsb ish"::"r"(zero):"memory");
		bool valid=true;
		for(size_t i=0;i<block;i++)valid=valid&&zero[i]==0;
		check(valid,"privileged DC ZVA zeroes Normal NC backing without an alignment fault");
	}else log_debug("privileged DC ZVA skipped, DCZID=0x%"FMT_H64,dczid);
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
	if(!failed)retained_alias();
	if(!failed)executable_reuse();
	vmalloc_mapping_reuse();
	log_info("Uncached SHM self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(shmem_uncached,"shmem-uncached","Uncached shared CPU aliases and IPC views",shmem_uncached_selftest,SELFTEST_DEFAULT);
