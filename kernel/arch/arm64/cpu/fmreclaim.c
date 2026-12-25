/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * fmreclaim: the small holes a kexec handover leaves in RAM.
 *
 * The old system marks every page it cannot prove free (kernel/mm/unusable.c).
 * Most of those lie in thousands of holes of a few pages: a boot library of
 * the next OS has no room for a map of them. The old system is gone, so a
 * page is still someone's only if
 *
 *  - a device writes it, or an IOMMU reads its tables there: every IOMMU must
 *    have its driver here and cut off what no driver here attached, which is
 *    why this waits for the last probes;
 *  - it was lent away and is not in our stage 2: a read aborts, recoverably
 *    (ESR 0x96000010), and a write does if we may only read it;
 *  - another owner shares it: no access tells, so the old system lists it
 *    (FMR_SHARED_PROP). Without the list nothing is tried.
 *
 * What passes gets a pattern, and fmr_verify() finds what changed later.
 *
 * fmreclaim=1 does this and keeps every page out of use, to measure whether
 * the holes can be taken back. Any abort but the expected one ends the run.
 * On /kernel/mm/reclaim, Measure tries again where an IOMMU was not ready to
 * let go, Verify checks the pattern again, and State says what they found.
 */
#define TAG "fmreclaim"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<platform.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/boot.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/tlb.h>
#include<kernel/mm/unusable.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<probe-access.h>
#include"fmreclaim-internal.h"

#define FMR_SEED UINT64_C(0x9e3779b97f4a7c15)
#define FMR_WINDOW ((size_t)FMR_HOLE_PAGES*PAGE_SIZE)
#define ESR_EC(_esr) (((_esr)>>26)&0x3fU)
#define ESR_EC_DATA_ABORT_SAME_EL 0x25U
#define ESR_FNV (UINT64_C(1)<<10)
#define ESR_DFSC(_esr) ((_esr)&0x3fU)
#define ESR_DFSC_EXTERNAL_ABORT 0x10U

static const char*const state_name[FMR_STATES]={
	"held","shared","lent","read_only","written","untried",
};

static uint32_t fmreclaim_on;

REGISTER_CMDLINE(fmreclaim){
	.key="fmreclaim=",.type=cmd_cb_unsigned,
	.target.uint32=&fmreclaim_on,.val_len=sizeof(fmreclaim_on),
	.min.uint32=0,.max.uint32=1,
};

static fmr_run*current_run;
static mutex run_lock=mutex_initiator("fmreclaim");

static int hardware_map(void*window,uint64_t phys,size_t len,bool device){
	memory_map_flags flags={.num=MEM_FLAG_RW|(device?0:MEM_FLAG_UNCACHED)};
	return mm_map_marked((uintn_t)window,(uintn_t)phys,len,device?MEM_MMIO:MEM_RESERVED,flags);
}

static void hardware_unmap(void*window,size_t len){
	(void)mm_unmap_virt((uintn_t)window,len);
	arch_flush_tlb_all();
}

static bool hardware_expected_abort(const volatile uint64_t*addr){
	uint64_t esr=arm64_probe_last_esr;
	return ESR_EC(esr)==ESR_EC_DATA_ABORT_SAME_EL&&ESR_DFSC(esr)==ESR_DFSC_EXTERNAL_ABORT&&
		((esr&ESR_FNV)||arm64_probe_last_far==(uint64_t)(uintptr_t)addr);
}

static const fmr_ops hardware={
	.map=hardware_map,
	.unmap=hardware_unmap,
	.read=arm64_probe_read64,
	.write=arm64_probe_write64,
	.expected_abort=hardware_expected_abort,
	.clean_invalidate=cache_wb_inv_data,
};

static uint32_t be32(const uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static uint64_t be64(const uint8_t*p){
	return (uint64_t)be32(p)<<32|be32(p+4);
}

int fmr_shared_check(const void*prop,int len,uint32_t*count){
	const uint8_t*p=prop;
	uint32_t n;
	if(!p)return ENOENT;
	if(len<8)return EBADMSG;
	if(be32(p)!=FMR_SHARED_VERSION)return ENOENT;
	n=be32(p+4);
	if(n>FMR_SHARED_MAX||(uint32_t)len<8U+n*16U)return EBADMSG;
	for(uint32_t i=0;i<n;i++){
		uint64_t base=be64(p+8U+i*16U),len=be64(p+16U+i*16U);
		if(len>UINT64_MAX-base)return EBADMSG;
		/* whoever makes the list names each buffer once: two that meet say it is not what it seems */
		for(uint32_t k=0;k<i;k++){
			uint64_t other=be64(p+8U+k*16U),size=be64(p+16U+k*16U);
			if(base-other<(size?:1U)||other-base<(len?:1U))return EBADMSG;
		}
	}
	*count=n;
	return 0;
}

bool fmr_shared_hit(const void*prop,uint32_t count,uint64_t base,uint64_t len){
	const uint8_t*p=(const uint8_t*)prop+8;
	for(uint32_t i=0;i<count;i++,p+=16){
		uint64_t at=be64(p),size=be64(p+8);
		if(at<base+len&&base<at+(size?:1U))return true;
	}
	return false;
}

uint64_t fmr_pattern(uint64_t phys){
	return phys*FMR_SEED^UINT64_C(0x3c3c3c3cc3c3c3c3);
}

/* A hole lies between two usable runs of one bank, in RAM the page allocator describes. */
size_t fmr_find(fdt tree,fmr_hole*holes,size_t cap){
	uint64_t bank,size;
	size_t count=0,run;
	for(int i=0;fdt_get_memory(tree,i,&bank,&size);i++){
		uintn_t at=(uintn_t)bank,end=(uintn_t)(bank+size),last=0;
		for(;(run=mm_usable_next(&at,end));at+=run,last=at){
			memory_map item;
			size_t len=at-last;
			if(!last||!len||len>=FMR_WINDOW||!mm_unusable_same_range(last,at))continue;
			if(!mm_lookup_phy_map_item(&item,last)||
				(item.type!=MEM_HEAP&&item.type!=MEM_AVAILABLE)||
				item.base+item.size<at)continue;
			if(holes&&count<cap)holes[count]=(fmr_hole){
				.base=last,.pages=(uint16_t)(len/PAGE_SIZE),.state=FMR_UNTRIED,
			};
			count++;
		}
	}
	return count;
}

/* Reads and writes back the first word of every page. False ends the run. */
static bool try_hole(fmr_run*run,fmr_hole*hole){
	const fmr_ops*ops=run->ops;
	size_t len=(size_t)hole->pages*PAGE_SIZE;
	fmr_state state=FMR_HELD;
	if(ops->map(run->window,hole->base,len,true)){
		run->stopped="a hole could not be mapped";
		return false;
	}
	for(size_t off=0;off<len&&state==FMR_HELD;off+=PAGE_SIZE){
		volatile uint64_t*word=(volatile uint64_t*)((uint8_t*)run->window+off);
		uint64_t value=0;
		if(ops->read(word,&value))state=FMR_LENT;
		else if(ops->write(word,value))state=FMR_READ_ONLY;
		if(state!=FMR_HELD&&!ops->expected_abort(word)){
			run->stopped="an access failed in a way a lent page does not";
			break;
		}
	}
	ops->unmap(run->window,len);
	if(run->stopped)return false;
	hole->state=state;
	return true;
}

static bool fill_hole(fmr_run*run,const fmr_hole*hole){
	const fmr_ops*ops=run->ops;
	size_t len=(size_t)hole->pages*PAGE_SIZE;
	uint64_t*words=run->window;
	if(ops->map(run->window,hole->base,len,false)){
		run->stopped="a hole could not be mapped";
		return false;
	}
	/* what the old system left dirty in a cache must not land on the pattern later */
	ops->clean_invalidate(words,len);
	for(size_t i=0;i<len/sizeof(*words);i++)
		*(volatile uint64_t*)&words[i]=fmr_pattern(hole->base+i*sizeof(*words));
	mem_barrier();
	ops->unmap(run->window,len);
	return true;
}

void fmr_try(fmr_run*run,const void*shared,uint32_t shared_count){
	for(size_t i=0;i<run->count;i++){
		fmr_hole*hole=&run->holes[i];
		if(fmr_shared_hit(shared,shared_count,hole->base,(uint64_t)hole->pages*PAGE_SIZE)){
			hole->state=FMR_SHARED;
			continue;
		}
		if(!try_hole(run,hole))return;
		if(hole->state==FMR_HELD&&!fill_hole(run,hole)){
			hole->state=FMR_UNTRIED;
			return;
		}
	}
}

size_t fmr_verify(fmr_run*run){
	const fmr_ops*ops=run->ops;
	size_t found=0;
	for(size_t i=0;i<run->count;i++){
		fmr_hole*hole=&run->holes[i];
		size_t len=(size_t)hole->pages*PAGE_SIZE;
		const volatile uint64_t*words=run->window;
		bool changed=false;
		if(hole->state!=FMR_HELD)continue;
		if(ops->map(run->window,hole->base,len,false))continue;
		for(size_t w=0;w<len/sizeof(*words);w++){
			uint64_t phys=hole->base+w*sizeof(*words),value=words[w];
			if(value==fmr_pattern(phys))continue;
			if(run->changed<FMR_CHANGES)run->changes[run->changed]=(fmr_change){
				.phys=phys,.value=value,.seconds=timer_read_milliseconds()/1000U,
			};
			run->changed++;
			found++;
			changed=true;
			/* one word a page is enough */
			w|=PAGE_SIZE/sizeof(*words)-1U;
		}
		ops->unmap(run->window,len);
		if(changed)hole->state=FMR_WRITTEN;
	}
	return found;
}

/* The first enabled IOMMU without a driver, or NULL: until each has one, a stream may still pass. */
static const char*unclaimed_iommu(fdt tree){
	int depth=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		device*dev;
		if(!fdt_getprop(tree,node,"#iommu-cells",NULL)||!fdt_is_enabled(tree,node))continue;
		dev=device_find_by_node(tree,node);
		if(!dev||!dev->driver)return fdt_get_name(tree,node,NULL);
	}
	return NULL;
}

static void count_pages(const fmr_run*run,size_t holes[FMR_STATES],size_t pages[FMR_STATES]){
	memset(holes,0,FMR_STATES*sizeof(*holes));
	memset(pages,0,FMR_STATES*sizeof(*pages));
	for(size_t i=0;i<run->count;i++){
		holes[run->holes[i].state]++;
		pages[run->holes[i].state]+=run->holes[i].pages;
	}
}

static int write_states(ipcbus_writer*w,const fmr_run*run){
	size_t holes[FMR_STATES],pages[FMR_STATES];
	int r=0;
	count_pages(run,holes,pages);
	for(unsigned i=0;!r&&i<FMR_STATES;i++){
		if((r=ipcbus_write_key(w,state_name[i])))break;
		if((r=ipcbus_write_map_begin(w)))break;
		if((r=ipcbus_write_key(w,"holes")))break;
		if((r=ipcbus_write_int(w,(int64_t)holes[i])))break;
		if((r=ipcbus_write_key(w,"pages")))break;
		if((r=ipcbus_write_int(w,(int64_t)pages[i])))break;
		r=ipcbus_write_map_end(w);
	}
	return r;
}

static int write_changes(ipcbus_writer*w,const fmr_run*run){
	int r=ipcbus_write_array_begin(w);
	for(size_t i=0;!r&&i<MIN(run->changed,(size_t)FMR_CHANGES);i++){
		char value[19];
		snprintf(value,sizeof(value),"0x%016llx",(unsigned long long)run->changes[i].value);
		if((r=ipcbus_write_map_begin(w)))break;
		if((r=ipcbus_write_key(w,"address")))break;
		if((r=ipcbus_write_int(w,(int64_t)run->changes[i].phys)))break;
		if((r=ipcbus_write_key(w,"value")))break;
		if((r=ipcbus_write_string(w,value)))break;
		if((r=ipcbus_write_key(w,"seconds")))break;
		if((r=ipcbus_write_int(w,(int64_t)run->changes[i].seconds)))break;
		r=ipcbus_write_map_end(w);
	}
	return r?:ipcbus_write_array_end(w);
}

static int read_state(ipcbus_writer*w,const ipcbus_kread*read,void*private){
	fmr_run*run=private;
	int r;
	(void)read;
	/* a check of every hole takes longer than a reader waits */
	if((r=mutex_trylock(&run_lock))!=0)return r;
	if((r=ipcbus_write_map_begin(w)))goto out;
	if((r=ipcbus_write_key(w,"stopped")))goto out;
	if((r=ipcbus_write_string(w,run->stopped?:"")))goto out;
	if((r=ipcbus_write_key(w,"syndrome")))goto out;
	if((r=ipcbus_write_int(w,(int64_t)run->abort_esr)))goto out;
	if((r=write_states(w,run)))goto out;
	if((r=ipcbus_write_key(w,"changed")))goto out;
	if((r=ipcbus_write_int(w,(int64_t)run->changed)))goto out;
	if((r=ipcbus_write_key(w,"changes")))goto out;
	if((r=write_changes(w,run)))goto out;
	r=ipcbus_write_map_end(w);
out:
	mutex_unlock(&run_lock);
	return r;
}

static void report(const fmr_run*run){
	size_t holes[FMR_STATES],pages[FMR_STATES];
	count_pages(run,holes,pages);
	if(run->stopped)log_warn("holes stay out of use: %s (syndrome 0x%llx)",run->stopped,
		(unsigned long long)run->abort_esr);
	log_info("%"FMT_S" small holes: %"FMT_S" pages accessible, %"FMT_S" shared, %"FMT_S" lent, %"FMT_S" read-only, %"FMT_S" not tried",
		run->count,pages[FMR_HELD],pages[FMR_SHARED],pages[FMR_LENT],pages[FMR_READ_ONLY],pages[FMR_UNTRIED]);
}

/* Why a device or an IOMMU may still use the old system's memory, or NULL. */
static const char*still_served(void){
	const char*iommu;
	/* a driver that deferred attaches in the pass this waits for */
	device_schedule_deferred_probe();
	device_flush_deferred_probe();
	if((iommu=unclaimed_iommu(fdt_address))){
		log_warn("%s has no driver",iommu);
		return "an IOMMU has no driver";
	}
	return iommu_drop_previous()?"an IOMMU still serves the old system":NULL;
}

static int call_measure(ipcbus_kcall*call,void*priv){
	(void)call;(void)priv;
	(void)fmr_measure_now();
	return 0;
}

static int call_verify(ipcbus_kcall*call,void*priv){
	fmr_run*run=priv;
	size_t found;
	(void)call;
	mutex_lock_uninterruptible(&run_lock);
	if((found=fmr_verify(run)))log_warn("%"FMT_S" pages of small holes were written to",found);
	mutex_unlock(&run_lock);
	return 0;
}

static fmr_run*create_run(void){
	ipcbus_kproperty*property;
	ipcbus_kmethod*method;
	fmr_run*run;
	int r;
	if(!fmreclaim_on||!mm_unusable_active()||!fdt_address||fdt_check_header(fdt_address))return NULL;
	if(!(run=zalloc(sizeof(*run))))return NULL;
	run->ops=&hardware;
	run->count=fmr_find(fdt_address,NULL,0);
	/* address space only: nothing touches the window but through a hole's mapping */
	if(!(run->window=vmalloc(FMR_WINDOW))||(run->count&&!(run->holes=vzalloc(run->count*sizeof(*run->holes))))){
		vfree(run->window);
		free(run);
		return NULL;
	}
	run->count=MIN(run->count,fmr_find(fdt_address,run->holes,run->count));
	if((r=ipcbus_kproperty_create_lazy("/kernel/mm/reclaim","State",IPCBUS_PROP_READONLY,
		IPCBUS_SYSTEM_ONLY|0400,NULL,read_state,run,&property))||
		(r=ipcbus_kmethod_create_group("/kernel/mm/reclaim","Measure",0,0,0700,call_measure,NULL,&method))||
		(r=ipcbus_kmethod_create_group("/kernel/mm/reclaim","Verify",0,0,0700,call_verify,run,&method)))
		log_error("reclaim state unavailable: %s",strerror(r));
	return run;
}

fmr_run*fmr_measure_now(void){
	const void*shared=NULL;
	uint32_t shared_count=0;
	int chosen,len=0,r;
	fmr_run*run;
	mutex_lock_uninterruptible(&run_lock);
	if(!current_run)current_run=create_run();
	if(!(run=current_run)||run->tried)goto out;
	if((chosen=fdt_path_offset(fdt_address,"/chosen"))>=0)
		shared=fdt_getprop(fdt_address,chosen,FMR_SHARED_PROP,&len);
	if((r=fmr_shared_check(shared,len,&shared_count)))
		run->stopped=r==ENOENT?"the old system gave no list of shared memory":"the list of shared memory is damaged";
	else if(!(run->stopped=still_served())){
		run->tried=true;
		fmr_try(run,shared,shared_count);
		if(run->stopped)run->abort_esr=arm64_probe_last_esr;
	}
	report(run);
out:
	mutex_unlock(&run_lock);
	return run;
}

static void measure_work(work_struct*work){
	(void)work;
	while(kernel_boot_wait_completed(60000)==ETIMEDOUT);
	(void)fmr_measure_now();
}
static DECLARE_WORK(measure_later,measure_work);

static void fmreclaim_init(void){
	if(fmreclaim_on&&mm_unusable_active())schedule_work(&measure_later);
}
REGISTER_PROBE_INIT(fmreclaim_init);
