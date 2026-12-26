/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<libfdt.h>
#include<kernel/core/fdt.h> /* before memory.h, which then declares the calls that take a tree */
#include "mm-selftest-private.h"
#include<crc.h>
#include<kernel/core/of.h>
#include<kernel/mm/unusable.h>
#include<kernel/core/driver.h>
#include<kernel/mm/fault.h>
#include<kernel/fs/devtmpfs.h>

static void put_be32(uint8_t*p,uint32_t v){
	p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v;
}

static void put_be64(uint8_t*p,uint64_t v){
	put_be32(p,(uint32_t)(v>>32));
	put_be32(p+4,(uint32_t)v);
}

/* two ranges: 20 pages at 1 GiB, 16 at 2 GiB; bits back to back */
#define FIX_BASE0 UL(0x40000000)
#define FIX_BASE1 UL(0x80000000)
#define FIX_LEN (MM_UNUSABLE_HEADER+2*16+5)

/* Recompute the checksum after a fixture field changed. */
static void unusable_seal(uint8_t*buf){
	static const uint8_t zero[4];
	uint32_t crc=crc32_update(0,buf,16);
	crc=crc32_update(crc,zero,4);
	crc=crc32_update(crc,buf+20,FIX_LEN-20);
	put_be32(buf+16,crc);
}

static size_t unusable_fixture(uint8_t*buf){
	uint8_t*bits=buf+MM_UNUSABLE_HEADER+2*16;
	memset(buf,0,80);
	put_be32(buf,MM_UNUSABLE_MAGIC);
	put_be32(buf+4,MM_UNUSABLE_VERSION);
	put_be32(buf+8,PAGE_SIZE);
	put_be32(buf+12,2);
	put_be64(buf+MM_UNUSABLE_HEADER,FIX_BASE0);
	put_be64(buf+MM_UNUSABLE_HEADER+8,20);
	put_be64(buf+MM_UNUSABLE_HEADER+16,FIX_BASE1);
	put_be64(buf+MM_UNUSABLE_HEADER+24,16);
	/* range 0 (bits 0-19): pages 0-1 and 4-11 unusable; range 1 (bits 20-35): pages 0-3 */
	bits[0]=0xf3;	/* bits 0,1,4-7 */
	bits[1]=0x0f;	/* bits 8-11 */
	bits[2]=0xf0;	/* bits 16-19 clear; 20-23, range 1 pages 0-3 */
	unusable_seal(buf);
	return FIX_LEN;
}

#define PG(base,n) ((base)+(uintn_t)(n)*(uintn_t)PAGE_SIZE)

/* The layout check: what a tree may hold and what it is refused for. */
static void unusable_format(void){
	uint8_t buf[80];
	size_t len=unusable_fixture(buf);
	check(mm_unusable_check(buf,len)==0,"unusable bitmap: a well formed one is accepted");
	check(mm_unusable_check(buf,len+8)==0,"unusable bitmap: room past the bits is allowed");
	buf[len-1]^=0x10;
	check(mm_unusable_check(buf,len)==EBADMSG,"unusable bitmap: a flipped bit fails the checksum");
	len=unusable_fixture(buf);
	put_be64(buf+MM_UNUSABLE_HEADER+16,FIX_BASE1+PAGE_SIZE);
	check(mm_unusable_check(buf,len)==EBADMSG,"unusable bitmap: a moved range fails the checksum");
	len=unusable_fixture(buf);
	put_be32(buf+4,MM_UNUSABLE_VERSION+1);
	check(mm_unusable_check(buf,len)==EPROTONOSUPPORT,"unusable bitmap: an unknown version is refused");
	len=unusable_fixture(buf);
	put_be32(buf+8,PAGE_SIZE*2);
	check(mm_unusable_check(buf,len)==EPROTONOSUPPORT,"unusable bitmap: an unknown granule is refused");
	len=unusable_fixture(buf);
	buf[0]^=1;
	check(mm_unusable_check(buf,len)==EINVAL,"unusable bitmap: a bad magic is refused");
	len=unusable_fixture(buf);
	check(mm_unusable_check(buf,len-1)==EINVAL,"unusable bitmap: one shorter than its bits is refused");
	put_be64(buf+MM_UNUSABLE_HEADER+16,PG(FIX_BASE0,1));
	unusable_seal(buf);
	check(mm_unusable_check(buf,len)==EINVAL,"unusable bitmap: overlapping ranges are refused");
	len=unusable_fixture(buf);
	put_be64(buf+MM_UNUSABLE_HEADER,FIX_BASE0+1);
	unusable_seal(buf);
	check(mm_unusable_check(buf,len)==EINVAL,"unusable bitmap: an unaligned range is refused");
	len=unusable_fixture(buf);
	put_be32(buf+12,MM_UNUSABLE_MAX_RANGES+1);
	check(mm_unusable_check(buf,len)==EINVAL,"unusable bitmap: too many ranges are refused");
}

static size_t shared_fixture(uint8_t*list,uint32_t version,uint64_t base,uint64_t size){
	static const uint8_t zero[4];
	size_t header=version==2U?16:8;
	memset(list,0,48);
	put_be32(list,version);
	put_be32(list+4,2);
	put_be64(list+header,FIX_BASE1);
	put_be64(list+header+8,4*PAGE_SIZE);
	put_be64(list+header+16,base);
	put_be64(list+header+24,size);
	if(version==2U)put_be32(list+8,crc32_update(crc32_update(crc32_update(0,list,8),zero,4),list+12,48-12));
	return header+32;
}

/* The list of memory the old system shares, against the bitmap in force. */
static void unusable_shared(void){
	uint8_t list[48];
	unsigned unmarked=0;
	size_t len=shared_fixture(list,1,FIX_BASE0+0x40,0);
	check(!mm_shared_check(list,len,&unmarked)&&!unmarked,"shared memory: entries the bitmap marks are fine");
	len=shared_fixture(list,1,PG(FIX_BASE0,2)+0x40,0);
	check(!mm_shared_check(list,len,&unmarked)&&unmarked==1U,"shared memory: a free page an address lies in is told");
	len=shared_fixture(list,1,PG(FIX_BASE0,1),0);
	check(!mm_shared_check(list,len,&unmarked)&&!unmarked,"shared memory: without a length the page after it is not judged");
	len=shared_fixture(list,1,PG(FIX_BASE0,1),PAGE_SIZE+1);
	check(!mm_shared_check(list,len,&unmarked)&&unmarked==1U,"shared memory: with one its last page is");
	check(mm_shared_check(list,len-1,&unmarked)==EINVAL,"shared memory: one shorter than its entries is not read");
	check(mm_shared_check(list,len+4,&unmarked)==EINVAL,"shared memory: nor one that ends within an entry");
	check(mm_shared_check(list,0,&unmarked)==EINVAL,"shared memory: nor an empty one");
	len=shared_fixture(list,1,PG(FIX_BASE0,1),UINT64_MAX);
	check(mm_shared_check(list,len,&unmarked)==EINVAL,"shared memory: nor one with an entry without an end");
	len=shared_fixture(list,2,PG(FIX_BASE0,2),0);
	check(!mm_shared_check(list,len,&unmarked)&&unmarked==1U,"shared memory: the version with a checksum is read");
	list[20]^=1;
	check(mm_shared_check(list,len,&unmarked)==EBADMSG,"shared memory: and not when that does not match");
	len=shared_fixture(list,3,PG(FIX_BASE0,2),0);
	check(mm_shared_check(list,len,&unmarked)==EPROTONOSUPPORT,"shared memory: a later version is not");
	len=shared_fixture(list,0,PG(FIX_BASE0,2),0);
	check(mm_shared_check(list,len,&unmarked)==ENODATA,"shared memory: a list the old system could not make is told apart");
}

/* What a bitmap in force says about pages and runs. */
static void unusable_queries(void){
	uint8_t buf[80];
	size_t len=unusable_fixture(buf);
	uintn_t at;
	size_t run;
	if(mm_unusable_test_set(buf,len)){
		check(false,"unusable bitmap: the fixture is adopted");
		return;
	}
	check(mm_unusable_active(),"unusable bitmap: a set bitmap is in force");
	unusable_shared();
	check(mm_page_unusable(FIX_BASE0>>PAGE_SIZE_BITS)&&!mm_page_unusable((FIX_BASE0>>PAGE_SIZE_BITS)+2),
		"unusable bitmap: set bits are unusable, clear ones usable");
	check(mm_page_unusable((FIX_BASE0>>PAGE_SIZE_BITS)+20)&&mm_page_unusable((FIX_BASE0>>PAGE_SIZE_BITS)-1),
		"unusable bitmap: a page outside every range is unusable");
	at=FIX_BASE0;
	run=mm_usable_next(&at,PG(FIX_BASE0,20));
	check(at==PG(FIX_BASE0,2)&&run==2*PAGE_SIZE,"unusable bitmap: the first usable run starts after the set bits");
	at+=run;
	run=mm_usable_next(&at,PG(FIX_BASE0,20));
	check(at==PG(FIX_BASE0,12)&&run==8*PAGE_SIZE,"unusable bitmap: runs end at the range's end");
	at+=run;
	check(mm_usable_next(&at,PG(FIX_BASE0,20))==0,"unusable bitmap: nothing usable after the last run");
	at=PG(FIX_BASE0,20);
	run=mm_usable_next(&at,PG(FIX_BASE1,16));
	check(at==PG(FIX_BASE1,4)&&run==12*PAGE_SIZE,"unusable bitmap: the gap between ranges is skipped");
	check(mm_range_has_unusable(PG(FIX_BASE0,1),2*PAGE_SIZE)&&!mm_range_has_unusable(PG(FIX_BASE0,2),2*PAGE_SIZE),
		"unusable bitmap: a range is refused only when it holds an unusable page");
	check(mm_unusable_bytes()==14*PAGE_SIZE,"unusable bitmap: it counts the pages it marks");
	at=PG(FIX_BASE0,-4);
	run=mm_unmarked_next(&at,PG(FIX_BASE0,20));
	check(at==PG(FIX_BASE0,-4)&&run==4*PAGE_SIZE,"unusable bitmap: for other entries a page outside every range is not marked");
	at=PG(FIX_BASE0,12);
	run=mm_unmarked_next(&at,PG(FIX_BASE1,16));
	check(at==PG(FIX_BASE0,12)&&run==FIX_BASE1-PG(FIX_BASE0,12),
		"unusable bitmap: an unmarked run goes on across the gap between ranges");
	at=FIX_BASE1;
	run=mm_unmarked_next(&at,PG(FIX_BASE1,16));
	check(at==PG(FIX_BASE1,4)&&run==12*PAGE_SIZE,"unusable bitmap: an unmarked run starts after the marked pages");
	/* 12 usable pages: range 0 has 10, range 1 has 12; never both over the gap */
	uintn_t first=0,last=0;
	check(mm_stretch_plan(FIX_BASE0,PG(FIX_BASE1,16),12*PAGE_SIZE,PAGE_SIZE,&first,&last)&&
		first==PG(FIX_BASE1,4)&&last==PG(FIX_BASE1,16),"unusable bitmap: a stretch stays inside one range");
	check(mm_unusable_same_range(PG(FIX_BASE0,2),PG(FIX_BASE0,19))&&!mm_unusable_same_range(PG(FIX_BASE0,2),FIX_BASE1),
		"unusable bitmap: pages of different ranges are told apart");
	mm_unusable_test_set(NULL,0);
	/* A bank split does not make an otherwise covered page unusable. */
	put_be64(buf+MM_UNUSABLE_HEADER+16,PG(FIX_BASE0,20));
	buf[MM_UNUSABLE_HEADER+2*16+2]=0x40;
	unusable_seal(buf);
	if(mm_unusable_test_set(buf,len)){
		check(false,"unusable bitmap: adjacent ranges are accepted");
		return;
	}
	check(!mm_range_has_unusable(PG(FIX_BASE0,19),3*PAGE_SIZE),
		"unusable bitmap: a covered run may cross adjacent banks");
	check(mm_range_has_unusable(PG(FIX_BASE0,19),4*PAGE_SIZE),
		"unusable bitmap: a set bit in the next bank still excludes the range");
	mm_unusable_test_set(NULL,0);
}

/*
 * Page-array chunks (256 descriptors) in runs just long enough for one: with
 * a 136-byte page that is 34,816 bytes in 9-page runs. 18 chunks need 18
 * runs; rounding the chunk to whole pages would take 17 and run short.
 */
static void unusable_chunk_runs(void){
	size_t unit=256U*sizeof(page),run_pages=(unit+PAGE_SIZE-1U)/PAGE_SIZE,stride=run_pages+1U;
	size_t pages=20U*stride,len=MM_UNUSABLE_HEADER+16U+(pages+7U)/8U;
	uint8_t*buf=zalloc(len);
	uintn_t first=0,last=0;
	if(!buf){
		check(false,"unusable bitmap: allocate the chunk run fixture");
		return;
	}
	put_be32(buf,MM_UNUSABLE_MAGIC);
	put_be32(buf+4,MM_UNUSABLE_VERSION);
	put_be32(buf+8,PAGE_SIZE);
	put_be32(buf+12,1);
	put_be64(buf+MM_UNUSABLE_HEADER,FIX_BASE0);
	put_be64(buf+MM_UNUSABLE_HEADER+8,pages);
	for(size_t i=run_pages;i<pages;i+=stride)buf[MM_UNUSABLE_HEADER+16U+i/8U]|=(uint8_t)(1U<<(i%8U));
	put_be32(buf+16,crc32_update(0,buf,len));
	if(mm_unusable_test_set(buf,len)){
		check(false,"unusable bitmap: the chunk run fixture is adopted");
		free(buf);
		return;
	}
	check(mm_stretch_plan(FIX_BASE0,PG(FIX_BASE0,pages),18U*unit,unit,&first,&last)&&
		first==FIX_BASE0&&last==PG(FIX_BASE0,17U*stride+run_pages),
		"unusable bitmap: a stretch counts whole chunks per run, not whole pages");
	mm_unusable_test_set(NULL,0);
	free(buf);
}

/*
 * A write-combine device window (a framebuffer) added late over a reserved
 * entry: device_mem_add() maps it through mm_map_kernel_phy_mem(), which
 * must leave the marked page in the middle unmapped and map its neighbours.
 */
static const driver unusable_wc_driver={.id="unusable-wc",.features={.write_combine=true}};
static const driver unusable_mmio_driver={.id="unusable-mmio"};

static void unusable_device_window(void){
	memory_map item;
	uintn_t phys=0;
	for(size_t i=0;!phys&&mm_get_phy_map_item(&item,MEM_RESERVED,i);i++){
		if(item.flags.bits.nomap)continue;
		for(uintn_t at=item.base+PAGE_SIZE;at+2*PAGE_SIZE<=item.base+item.size;at+=PAGE_SIZE)
			if(mm_page_unusable(at>>PAGE_SIZE_BITS)&&
				!mm_page_unusable((at>>PAGE_SIZE_BITS)-1)&&!mm_page_unusable((at>>PAGE_SIZE_BITS)+1)){
				phys=at;
				break;
			}
	}
	if(!phys){
		check(false,"handover: a reserved entry holds a marked page between usable ones");
		return;
	}
	device*dev=zalloc(sizeof(*dev));
	if(!dev){
		check(false,"handover: allocate the device window fixture");
		return;
	}
	strncpy(dev->id,"unusable-wc",sizeof(dev->id)-1);
	dev->driver=&unusable_wc_driver;
	spinlock_init(&dev->lock);
	memory_map_flags rw={.num=MEM_FLAG_RW};
	device*mmio_dev=zalloc(sizeof(*mmio_dev));
	if(!mmio_dev){
		check(false,"handover: allocate the plain MMIO fixture");
		free(dev);
		return;
	}
	strncpy(mmio_dev->id,"unusable-mmio",sizeof(mmio_dev->id)-1);
	mmio_dev->driver=&unusable_mmio_driver;
	spinlock_init(&mmio_dev->lock);
	device_mem*plain_mem=device_mem_add(mmio_dev,phys,PAGE_SIZE);
	check(!plain_mem,"handover: a plain MMIO window over a marked page is refused");
	if(plain_mem)(void)device_mem_remove(mmio_dev,plain_mem->base);
	free(mmio_dev);
	/* a request that covers a marked page is refused whole: nothing of it is mapped */
	device_mem*mem=device_mem_add(dev,phys-PAGE_SIZE,3*PAGE_SIZE);
	check(!mem&&mm_virt_to_phys(mm_phys_to_virt(phys))!=phys,
		"handover: a late device window over a marked page is refused");
	if(mem)(void)device_mem_remove(dev,mem->base);
	free(dev);
	void*alias=vmap_phys(phys-PAGE_SIZE,3*PAGE_SIZE,MEM_RESERVED,rw);
	if(alias)vfree(alias);
	check(!alias,"handover: a vmap alias over a marked page is refused");
	void*marked=vmap_phys(phys,PAGE_SIZE,MEM_RESERVED,rw);
	if(marked)vfree(marked);
	check(!marked,"handover: a range of marked pages only is not mapped at all");
	/* unmarked neighbours still map, and unmapping one twice is an error */
	void*plain=vmap_phys(phys-PAGE_SIZE,PAGE_SIZE,MEM_RESERVED,rw);
	int first=plain?mm_unmap_virt((uintn_t)plain,PAGE_SIZE):EINVAL;
	int second=plain?mm_unmap_virt((uintn_t)plain,PAGE_SIZE):EINVAL;
	if(plain&&!mm_map_virt_to_phy((uintn_t)plain,phys-PAGE_SIZE,PAGE_SIZE,MEM_RESERVED,rw))vfree(plain);
	check(plain&&!first&&second==EFAULT,"handover: unmapping an unmarked page twice still reports EFAULT");
}

/*
 * Device memory outside every range of the bitmap is not marked: it maps as
 * before, and a hole in it or an unmap past its end stays an error.
 */
static void unusable_mmio_holes(void){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	memory_map item;
	uintn_t mmio=0;
	/* the first MMIO entry with three pages, outside the RAM ranges by construction */
	for(size_t i=0;!mmio&&mm_get_phy_map_item(&item,MEM_MMIO,i);i++)
		if(item.size>=3*PAGE_SIZE&&!(item.base%PAGE_SIZE)&&!mm_range_marked(item.base,3*PAGE_SIZE))mmio=item.base;
	if(!mmio){
		check(false,"handover: find an MMIO window of three pages");
		return;
	}
	uint8_t*window=vmap_phys(mmio,3*PAGE_SIZE,MEM_MMIO,rw);
	if(!window){
		check(false,"handover: map an MMIO window outside the bitmap");
		return;
	}
	int middle=mm_unmap_virt((uintn_t)window+PAGE_SIZE,PAGE_SIZE);
	int whole=mm_unmap_virt((uintn_t)window,3*PAGE_SIZE);
	check(!middle&&whole==EFAULT,"handover: a hole in an MMIO mapping outside the bitmap reports EFAULT");
	/* the strict unmap took the first page and stopped at the hole: put both back, then free */
	int restored=mm_map_virt_to_phy((uintn_t)window,mmio,2*PAGE_SIZE,MEM_MMIO,rw);
	if(!restored)vfree(window);
	uint8_t*one=vmap_phys(mmio,PAGE_SIZE,MEM_MMIO,rw);
	int overrun=one?mm_unmap_virt((uintn_t)one,2*PAGE_SIZE):EINVAL;
	if(one&&!mm_map_virt_to_phy((uintn_t)one,mmio,PAGE_SIZE,MEM_MMIO,rw))vfree(one);
	check(!restored&&one&&overrun==EFAULT,"handover: an unmap past a mapping into its guard page reports EFAULT");
	check(!mm_range_marked(mmio,3*PAGE_SIZE)&&!mm_range_marked(0,PAGE_SIZE),
		"handover: pages outside every range of the bitmap are not marked");
}

/* A boot that is no kexec handover filters nothing. */
static void unusable_absent(void){
	memory_map item;
	bool whole=true;
	check(!mm_unusable_active()&&mm_unusable_bytes()==0,"no handover: no bitmap is in force");
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_HEAP,i);i++){
		uintn_t at=item.base;
		size_t run=mm_usable_next(&at,item.base+item.size);
		if(at!=item.base||run!=item.size||mm_page_unusable(item.base>>PAGE_SIZE_BITS)||
			mm_range_has_unusable(item.base,item.size))whole=false;
	}
	check(whole,"no handover: every RAM bank is one usable run");
}

/* A handover whose bitmap was refused leaves no memory range safe to map. */
static void unusable_refused_ranges(void){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	memory_map item;
	uintn_t mmio=0;
	uintn_t memory=0;
	for(size_t i=0;!mmio&&mm_get_phy_map_item(&item,MEM_MMIO,i);i++)
		if(item.size>=PAGE_SIZE&&!(item.base%PAGE_SIZE))mmio=item.base;
	for(size_t i=0;!memory&&mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++)
		if(item.size>=PAGE_SIZE&&!(item.base%PAGE_SIZE))memory=item.base;
	for(size_t i=0;!memory&&mm_get_phy_map_item(&item,MEM_HEAP,i);i++)
		if(item.size>=PAGE_SIZE&&!(item.base%PAGE_SIZE))memory=item.base;
	check(!mm_range_marked(mmio,PAGE_SIZE),"no handover: a page is not marked without a bitmap");
	mm_unusable_test_refuse(true);
	bool any=mm_range_marked(mmio,PAGE_SIZE)&&mm_range_marked(0,PAGE_SIZE),none=!mm_range_marked(mmio,0);
	void*alias=memory?vmap_phys(memory,PAGE_SIZE,MEM_AVAILABLE,rw):NULL;
	if(alias)vfree(alias);
	mm_unusable_test_refuse(false);
	check(any&&none,"refused handover: every non-empty range counts as marked");
	check(memory&&!alias,"refused handover: no memory range is mapped before the fatal check");
}

/* A kexec handover boot: no marked page of a bank is mapped or in the allocator. */
/* Whether pfn lies inside one of the bitmap's ranges and its bit is set. */
static bool unusable_marked(uintn_t pfn){
	uintn_t at=pfn<<PAGE_SIZE_BITS;
	return mm_unmarked_next(&at,at+PAGE_SIZE)==0;
}

/* /dev/mem on a marked page: refused, not a fault on its missing linear alias. */
static void unusable_devmem(void){
	memory_map item;
	uintn_t phys=0;
	for(size_t i=0;!phys&&mm_get_phy_map_item(&item,MEM_HEAP,i);i++)
		for(uintn_t pfn=item.base>>PAGE_SIZE_BITS;pfn<(item.base+item.size)>>PAGE_SIZE_BITS;pfn++)
			if(mm_page_unusable(pfn)){phys=pfn<<PAGE_SIZE_BITS;break;}
	const file_operations*ops=memdev_test_ops();
	if(!phys||!ops||!ops->read||!ops->write){
		check(false,"handover: /dev/mem and a marked page of a bank to try it on");
		return;
	}
	file*fo=zalloc(sizeof(*fo));
	uint8_t byte=0;
	size_t done=1;
	off_t pos=(off_t)phys;
	if(!fo){
		check(false,"handover: allocate the /dev/mem file fixture");
		return;
	}
	int rr=ops->read(fo,&byte,1,&done,&pos);
	check(rr==EACCES&&!done&&pos==(off_t)phys,"handover: /dev/mem read of a marked page is refused");
	done=1;
	int wr=ops->write(fo,&byte,1,&done,&pos);
	check(wr==EACCES&&!done&&pos==(off_t)phys,"handover: /dev/mem write of a marked page is refused");
	free(fo);
}

static void unusable_honoured(void){
	memory_map item;
	size_t marked=0,mapped=0,managed=0,other=0;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_HEAP,i);i++){
		for(uintn_t pfn=item.base>>PAGE_SIZE_BITS;pfn<(item.base+item.size)>>PAGE_SIZE_BITS;pfn++){
			uintn_t phys=pfn<<PAGE_SIZE_BITS;
			page*p;
			if(!mm_page_unusable(pfn))continue;
			marked++;
			if(mm_virt_to_phys(mm_phys_to_virt(phys))==phys&&mapped++<4)
				log_warn("marked page 0x%"FMT_HN" is mapped (RAM bank)",phys);
			if((p=pfn_to_page(pfn))&&(p->properties&PAGE_PROP_MANAGED))managed++;
		}
	}
	/* reserved, reusable and kernel entries inside the old system's RAM too */
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++){
		if(item.type==MEM_HEAP||item.type==MEM_AVAILABLE||item.type==MEM_MMIO)continue;
		for(uintn_t pfn=item.base>>PAGE_SIZE_BITS;pfn<(item.base+item.size)>>PAGE_SIZE_BITS;pfn++){
			uintn_t phys=pfn<<PAGE_SIZE_BITS;
			if(!unusable_marked(pfn))continue;
			other++;
			if(mm_virt_to_phys(mm_phys_to_virt(phys))==phys&&mapped++<4)
				log_warn("marked page 0x%"FMT_HN" is mapped (entry type %d at 0x%"FMT_H64")",
					phys,(int)item.type,item.base);
		}
	}
	log_info("unusable bitmap in force: %"FMT_S" marked pages in the RAM banks and %"FMT_S" in other entries, "
		"%"FMT_S" mapped, %"FMT_S" managed",marked,other,mapped,managed);
	/* an entry added late (a framebuffer, a reservation) goes through mm_mmu_update() too */
	uintn_t late=0;
	for(size_t i=0;!late&&mm_get_phy_map_item(&item,MEM_HEAP,i);i++)
		for(uintn_t pfn=item.base>>PAGE_SIZE_BITS;pfn<(item.base+item.size)>>PAGE_SIZE_BITS;pfn++)
			if(mm_page_unusable(pfn)){late=pfn<<PAGE_SIZE_BITS;break;}
	if(late){
		memory_map entry={.base=late,.size=PAGE_SIZE,.type=MEM_RESERVED,.flags={.num=MEM_FLAG_RW}};
		mm_mmu_update(&entry);
		check(mm_virt_to_phys(mm_phys_to_virt(late))!=late,"handover: a late map update leaves a marked page unmapped");
#if defined(__aarch64__)
		/* the identity root (TTBR0) is split too, and its unmarked neighbours stay mapped */
		mmu_table*linear=(mmu_table*)mm_phys_to_virt((uintn_t)mmu_linear_table);
		bool lo=!mm_page_unusable((late>>PAGE_SIZE_BITS)-1),hi=!mm_page_unusable((late>>PAGE_SIZE_BITS)+1);
		check(!mmu_lookup_map_in(linear,late,NULL),"handover: a late map update leaves a marked page out of the identity root");
		check((!lo||mmu_lookup_map_in(linear,late-PAGE_SIZE,NULL))&&(!hi||mmu_lookup_map_in(linear,late+PAGE_SIZE,NULL)),
			"handover: a late map update keeps the unmarked neighbours in the identity root");
#endif
	}
	unusable_devmem();
	unusable_device_window();
	unusable_mmio_holes();
	check(marked>0,"handover: the bitmap marks pages in the RAM banks");
	check(!mapped,"handover: no marked page is mapped, in RAM or in a reserved entry");
	check(!managed,"handover: no marked page is in the allocator");
}

static bool handover_pool(const char*prefix,memory_map*pool){
	int rsv=fdt_path_offset(fdt_address,"/reserved-memory"),at;
	if(rsv>=0)fdt_for_each_subnode(at,fdt_address,rsv)
		if(!strncmp(fdt_get_name(fdt_address,at,NULL)?:"",prefix,strlen(prefix)))
			return !mm_fdt_reserved_map(fdt_address,at,0,pool)&&pool->size;
	return false;
}

/* A pool with a marked page in every 64 KiB, named by a device without a driver: the rest of it is RAM again. */
static void unusable_pool(void){
	memory_map pool={0},item;
	size_t usable=0,back=0,kept=0,entries=0;
	/* this test runs before the first probe round, which ends with it */
	of_reserved_memory_reclaim();
	for(unsigned i=0;i<2;i++){
		if(!handover_pool(i?"handover-outside@":"handover-uncovered@",&pool)){
			check(false,"handover: find the pools outside the bitmap and /memory");
			return;
		}
		kept=0;
		for(uint64_t phys=pool.base;phys<pool.base+pool.size;phys+=PAGE_SIZE)kept+=mm_physical_managed(phys,PAGE_SIZE);
		check(!kept,i?"handover: a pool this boot's /memory does not hold stays reserved whole":
			"handover: a pool the bitmap does not cover stays reserved whole");
	}
	kept=0;
	if(!handover_pool("handover-reusable@",&pool)){
		check(false,"handover: find the reusable pool");
		return;
	}
	for(uint64_t phys=pool.base;phys<pool.base+pool.size;phys+=PAGE_SIZE){
		bool managed=mm_physical_managed(phys,PAGE_SIZE);
		if(mm_page_unusable((uintn_t)(phys>>PAGE_SIZE_BITS)))kept+=managed;
		else usable++,back+=managed;
	}
	/* an entry added below it meanwhile moves the pool's to the next index: the same base is the same entry */
	uint64_t seen=UINT64_MAX;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++)
		if(item.base<pool.base+pool.size&&item.base+item.size>pool.base&&item.base!=seen)entries++,seen=item.base;
	check(usable&&usable<pool.size/PAGE_SIZE,"handover: the reusable pool is partly in use by the old system");
	check(back==usable,"handover: every free page of the pool goes to the allocator");
	check(!kept,"handover: no page the old system uses does");
	check(entries==1,"handover: the pool takes one map entry, not one for each run");
}

void test_unusable(void){
	if(mm_unusable_active()){
		unusable_pool();
		unusable_honoured();
		return;
	}
	unusable_absent();
	unusable_format();
	unusable_refused_ranges();
	unusable_queries();
	unusable_chunk_runs();
}
