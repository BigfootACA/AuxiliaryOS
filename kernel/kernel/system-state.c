/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "system-state"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/system-state.h>
#include<kernel/core/identity.h>
#include<kernel/core/irq.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/core/of.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/swap.h>
#include<kernel/time/timer.h>
#if defined(__aarch64__)
#include<arch/arm64/cpu-identity.h>
#endif
#ifdef CONFIG_FULL_SELFTEST
#include<kernel/tests/system-memory.h>
#endif

static mutex state_lock=mutex_initiator("system-state");
static uint64_t state_generation=1;
static uint64_t topology_signature,interrupt_signature,filesystem_generation;
static system_memory_test_hook memory_test_hook;
static void*memory_test_data;

void system_memory_set_test_hook(system_memory_test_hook hook,void*data){
	memory_test_hook=hook;
	memory_test_data=data;
}

#ifdef CONFIG_FULL_SELFTEST
static task*memory_test_owner;
static system_memory memory_test_sample;

int system_memory_selftest_override(const system_memory*sample){
	task*self=task_current();
	int r=0;
	if(!self)return EINVAL;
	mutex_lock_uninterruptible(&state_lock);
	if(memory_test_owner&&memory_test_owner!=self){
		r=EBUSY;
	}else{
		memory_test_owner=sample?self:NULL;
		memory_test_sample=sample?*sample:(system_memory){0};
	}
	mutex_unlock(&state_lock);
	return r;
}
#endif

#if defined(__aarch64__)
#define SYSTEM_CPU_MODEL "ARMv8 Processor rev 0"
static const char*const cpu_features[]={"fp","asimd"};
#elif defined(__arm__)
#define SYSTEM_CPU_MODEL "ARMv7 Processor rev 0"
static const char*const cpu_features[]={"swp","half","thumb","fastmult","vfp"};
#elif defined(__x86_64__)
#define SYSTEM_CPU_MODEL "x86_64 processor"
static const char*const cpu_features[]={};
#else
#define SYSTEM_CPU_MODEL "processor"
static const char*const cpu_features[]={};
#endif

uint64_t system_sample_ns(void){
	uint64_t tick=timer_read_tick(),freq=timer_read_freq();
	if(!freq)return 0;
	return tick/freq*1000000000ULL+tick%freq*1000000000ULL/freq;
}

uint64_t system_generation(void){
	return __atomic_load_n(&state_generation,__ATOMIC_ACQUIRE);
}

void system_note_identity_change(void){
	mutex_lock_uninterruptible(&state_lock);
	__atomic_add_fetch(&state_generation,1,__ATOMIC_RELEASE);
	mutex_unlock(&state_lock);
}

static uint64_t mix(uint64_t sign,uint64_t value){
	sign^=value;
	return sign*1099511628211ULL;
}

static uint64_t note_generation(uint64_t sign,uint64_t*signature){
	uint64_t generation;
	mutex_lock_uninterruptible(&state_lock);
	if(*signature!=sign){
		*signature=sign;
		generation=__atomic_add_fetch(&state_generation,1,__ATOMIC_RELEASE);
	}else generation=__atomic_load_n(&state_generation,__ATOMIC_ACQUIRE);
	mutex_unlock(&state_lock);
	return generation;
}

void system_identity_get(kernel_identity*out){
	kernel_identity_get(out);
}

static void system_memory_snapshot_hooked(system_memory*out){
	if(!out)return;
	if(memory_test_hook){
		memory_test_hook(out,memory_test_data);
		return;
	}
#ifdef CONFIG_FULL_SELFTEST
	/* Property getters run on workers and share the fixture's sample. */
	mutex_lock_uninterruptible(&state_lock);
	if(memory_test_owner){
		*out=memory_test_sample;
		mutex_unlock(&state_lock);
		return;
	}
	mutex_unlock(&state_lock);
#endif
	memzero(out,sizeof(*out));
	mm_page_counts pages;
	mm_page_counts_get(&pages);
	/* reusable pools drivers hold count as used memory, as CMA does on Linux */
	size_t total=pages.total+of_reserved_memory_held_pages(),free=pages.free;
	out->sample_ns=system_sample_ns();
	out->total_bytes=(uint64_t)total*PAGE_SIZE;
	out->free_bytes=(uint64_t)free*PAGE_SIZE;
	/* The allocator has no page-cache or reclaim model; free is the lower bound. */
	out->have_available=true;
	out->available_bytes=out->free_bytes;
	out->have_swap=true;
	out->swap_total_bytes=(uint64_t)mm_swap_capacity()*PAGE_SIZE;
	out->swap_free_bytes=(uint64_t)(mm_swap_capacity()-mm_swap_used())*PAGE_SIZE;
}

void system_memory_snapshot(system_memory*out){
	system_memory_snapshot_hooked(out);
}

void system_memory_get(system_memory*out){
	system_memory_snapshot_hooked(out);
}

void system_uptime_get(system_uptime*out){
	uint64_t now,busy,idle=0;
	size_t cpus=0;
	if(!out)return;
	memzero(out,sizeof(*out));
	out->sample_ns=system_sample_ns();
	out->uptime_ns=timer_read_milliseconds()*1000000ULL;
	for(size_t i=0;sched_cpu_busy_time(i,&now,&busy);i++){
		uint64_t uptime=now;
		if(uptime>busy&&UINT64_MAX-idle>=uptime-busy)idle+=uptime-busy;
		cpus++;
	}
	if(cpus){
		out->have_idle_cpu=true;
		out->idle_cpu_ns=idle*1000000ULL;
	}
}

void system_load_get(system_load*out){
	size_t written=0,total=0;
	if(!out)return;
	memzero(out,sizeof(*out));
	out->sample_ns=system_sample_ns();
	out->runnable=sched_runnable_count();
	(void)task_pid_snapshot(NULL,0,&written,&total);
	out->tasks=total;
}

static uint64_t topology_sign(void){
	uint64_t sign=1469598103934665603ULL;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=__atomic_load_n(&cpus_virt_map[i],__ATOMIC_ACQUIRE);
		if(!c)continue;
		sign=mix(sign,i);
		sign=mix(sign,c->status);
		sign=mix(sign,c->cpu_id);
	}
	return sign;
}

static size_t topology_fill(system_cpu*rows,size_t cap,uint64_t*sign_out){
	size_t count=0;
	uint64_t sign=1469598103934665603ULL;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=__atomic_load_n(&cpus_virt_map[i],__ATOMIC_ACQUIRE);
		if(!c)continue;
		sign=mix(sign,i);
		sign=mix(sign,c->status);
		sign=mix(sign,c->cpu_id);
		if(count<cap){
			system_cpu*row=&rows[count];
			memzero(row,sizeof(*row));
			row->cpu=i;
			row->present=true;
			row->possible=true;
			row->online=c->status==CPU_RUNNING;
			row->bogomips_x100=timer_read_freq()/5000U;
		#if defined(__aarch64__)
			arm_cpu_identity identity;
			if(arm_cpu_identity_get(i,&identity))row->midr=identity.midr;
			#endif
			strlcpy(row->model,SYSTEM_CPU_MODEL,sizeof(row->model));
			row->features=cpu_features;
			row->nfeatures=ARRAYLEN(cpu_features);
		}
		count++;
	}
	if(sign_out)*sign_out=sign;
	return count;
}

int system_cpu_topology_get(system_cpu**rows,system_snapshot_info*info){
	if(!rows||!info)return EINVAL;
	*rows=NULL;
	memzero(info,sizeof(*info));
	for(unsigned attempt=0;attempt<4;attempt++){
		uint64_t before=topology_sign(),after=0;
		size_t count=topology_fill(NULL,0,NULL);
		system_cpu*items=count?malloc(count*sizeof(*items)):NULL;
		if(count&&!items)return ENOMEM;
		size_t got=topology_fill(items,count,&after);
		if(before==after&&got==count){
			*rows=items;
			info->sample_ns=system_sample_ns();
			info->generation=note_generation(after,&topology_signature);
			info->count=count;
			info->bytes=count*96;
			return 0;
		}
		free(items);
	}
	return EAGAIN;
}

int system_cpu_accounting_get(system_accounting**rows,system_snapshot_info*info){
	system_cpu*cpus=NULL;
	system_snapshot_info topology;
	int r;
	if(!rows||!info)return EINVAL;
	*rows=NULL;
	memzero(info,sizeof(*info));
	if((r=system_cpu_topology_get(&cpus,&topology)))return r;
	system_accounting*items=topology.count?malloc(topology.count*sizeof(*items)):NULL;
	if(topology.count&&!items){free(cpus);return ENOMEM;}
	for(size_t i=0;i<topology.count;i++){
		memzero(&items[i],sizeof(items[i]));
		items[i].cpu=cpus[i].cpu;
		items[i].sample_ns=topology.sample_ns;
	}
	free(cpus);
	*rows=items;
	*info=topology;
	info->bytes=topology.count*80;
	return 0;
}

static void filesystem_sort(system_filesystem*rows,size_t count){
	for(size_t i=1;i<count;i++){
		system_filesystem row=rows[i];
		size_t j=i;
		while(j&&strcmp(rows[j-1].name,row.name)>0){
			rows[j]=rows[j-1];
			j--;
		}
		rows[j]=row;
	}
}

int system_filesystems_get(system_filesystem**rows,system_snapshot_info*info){
	if(!rows||!info)return EINVAL;
	*rows=NULL;
	memzero(info,sizeof(*info));
	for(unsigned attempt=0;attempt<4;attempt++){
		fs_driver**drivers=NULL;
		size_t initial=0,written=0,total=0;
		int r=fs_driver_snapshot(NULL,0,&written,&initial);
		if(r)return r;
		if(initial>SIZE_MAX/sizeof(*drivers))return EOVERFLOW;
		drivers=initial?malloc(initial*sizeof(*drivers)):NULL;
		if(initial&&!drivers)return ENOMEM;
		if((r=fs_driver_snapshot(drivers,initial,&written,&total))){
			free(drivers);
			return r;
		}
		if(total>initial){
			free(drivers);
			continue;
		}
		system_filesystem*items=written?malloc(written*sizeof(*items)):NULL;
		if(written&&!items){free(drivers);return ENOMEM;}
		for(size_t i=0;i<written;i++){
			memzero(&items[i],sizeof(items[i]));
			strlcpy(items[i].name,drivers[i]->name,sizeof(items[i].name));
			items[i].nodev=!drivers[i]->requires_device;
		}
		free(drivers);
		filesystem_sort(items,written);
		*rows=items;
		info->sample_ns=system_sample_ns();
		info->generation=note_generation(fs_driver_generation(),&filesystem_generation);
		info->count=written;
		info->bytes=written*32;
		return 0;
	}
	return EAGAIN;
}

int system_interrupts_get(system_interrupt**rows,system_snapshot_info*info){
	unsigned cursor=0;
	system_interrupt*items=NULL;
	size_t count=0,capacity=0;
	uint64_t sign=1469598103934665603ULL;
	irq_stat stat;
	if(!rows||!info)return EINVAL;
	*rows=NULL;
	memzero(info,sizeof(*info));
	while(irq_stat_next(&cursor,&stat)){
		if(count==capacity){
			size_t want=capacity?capacity*2:64;
			system_interrupt*grown=realloc(items,want*sizeof(*items));
			if(!grown){free(items);return ENOMEM;}
			items=grown;
			capacity=want;
		}
		system_interrupt*row=&items[count++];
		memzero(row,sizeof(*row));
		row->irq=stat.irq;
		row->hwirq=stat.hwirq;
		row->count=stat.count;
		row->enabled=stat.enabled;
		row->type=stat.type;
		strlcpy(row->controller,stat.chip?:"unknown",sizeof(row->controller));
		memcpy(row->cpu_count,stat.cpu_count,sizeof(row->cpu_count));
		strlcpy(row->name,stat.name?:"(unnamed)",sizeof(row->name));
		/* Counts are values; cursor validity follows membership. */
		sign=mix(sign,stat.irq);
		sign=mix(sign,stat.hwirq);
		sign=mix(sign,stat.enabled);
		for(const char*p=row->name;*p;p++)sign=mix(sign,(unsigned char)*p);
	}
	*rows=items;
	info->sample_ns=system_sample_ns();
	info->generation=note_generation(sign,&interrupt_signature);
	info->count=count;
	info->bytes=count*96;
	return 0;
}

size_t system_cpu_ticks(uint64_t*ticks,size_t cap){
	size_t count=0;
	if(!ticks)return 0;
	for(size_t i=0;i<cap;i++){
		uint64_t value;
		if(!sched_cpu_ticks(i,&value))break;
		ticks[count++]=value;
	}
	return count;
}
