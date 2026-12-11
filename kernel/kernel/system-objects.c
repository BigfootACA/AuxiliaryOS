/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "system-objects"
#include<defines.h>
#include<app-accounting.h>
#include<kernel/task/app-accounting.h>
#include<errno.h>
#include<limits.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/core/system-state.h>
#include<kernel/core/sysrq.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ns/capable.h>
#include<kernel/mm/lmk.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

#define SYSTEM_PATH "/kernel/system"
#define SYSTEM_PAGE_MAX 64

enum{
	SYS_PROP_IDENTITY,SYS_PROP_MEMORY,SYS_PROP_UPTIME,SYS_PROP_CPU_TOPOLOGY,
	SYS_PROP_CPU_ACCOUNTING,SYS_PROP_LOAD,SYS_PROP_FILESYSTEMS,
	SYS_PROP_INTERRUPTS,SYS_PROP_GENERATION,SYS_PROP_CAPABILITIES,
	SYS_PROP_REBOOT_TIMEOUT,SYS_PROP_APP_RECLAIM,
};

static kobject_bus*system_bus;
static ipcbus_kchannel*system_app_reclaim_events;
static void system_sample_workfn(work_struct*work);
static DECLARE_DELAYED_WORK(system_sample_work,system_sample_workfn);

static int system_suspend(ipcbus_kcall*call,void*data){
	(void)call;(void)data;
	/* Do not acknowledge until firmware accepts the reversible transition. */
	return kern_reboot(REBOOT_SUSPEND);
}

static void system_schedule_sample(unsigned int id){
	if(system_bus&&kobject_bus_listening(system_bus,id))
		queue_delayed_work(system_wq,&system_sample_work,1000);
}

static int system_write_identity(ipcbus_writer*w){
	kernel_identity identity;
	system_identity_get(&identity);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sysname");ipcbus_write_string(w,identity.sysname);
	ipcbus_write_key(w,"release");ipcbus_write_string(w,identity.release);
	ipcbus_write_key(w,"version");ipcbus_write_string(w,identity.version);
	ipcbus_write_key(w,"machine");ipcbus_write_string(w,identity.machine);
	ipcbus_write_key(w,"nodename");ipcbus_write_string(w,identity.nodename);
	ipcbus_write_key(w,"build_id");ipcbus_write_string(w,identity.build_id);
	ipcbus_write_map_end(w);
	return 0;
}

static int system_write_memory(ipcbus_writer*w){
	system_memory memory;
	system_memory_snapshot(&memory);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,memory.sample_ns);
	ipcbus_write_key(w,"total_bytes");ipcbus_write_int(w,memory.total_bytes);
	ipcbus_write_key(w,"free_bytes");ipcbus_write_int(w,memory.free_bytes);
	ipcbus_write_key(w,"available_bytes");
	if(memory.have_available)ipcbus_write_int(w,memory.available_bytes);else ipcbus_write_null(w);
	ipcbus_write_key(w,"buffers_bytes");
	if(memory.have_buffers)ipcbus_write_int(w,memory.buffers_bytes);else ipcbus_write_null(w);
	ipcbus_write_key(w,"cached_bytes");
	if(memory.have_cached)ipcbus_write_int(w,memory.cached_bytes);else ipcbus_write_null(w);
	ipcbus_write_key(w,"slab_bytes");
	if(memory.have_slab)ipcbus_write_int(w,memory.slab_bytes);else ipcbus_write_null(w);
	ipcbus_write_key(w,"swap_total_bytes");
	if(memory.have_swap)ipcbus_write_int(w,memory.swap_total_bytes);else ipcbus_write_null(w);
	ipcbus_write_key(w,"swap_free_bytes");
	if(memory.have_swap)ipcbus_write_int(w,memory.swap_free_bytes);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return 0;
}

static int system_write_app_reclaim(ipcbus_writer*w){
	mm_lmk_status status;
	mm_lmk_status_get(&status);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"level");ipcbus_write_string(w,status.low?"low":"normal");
	ipcbus_write_key(w,"episode");ipcbus_write_int(w,status.episode);
	ipcbus_write_key(w,"claimed");ipcbus_write_int(w,status.claimed);
	ipcbus_write_key(w,"released");ipcbus_write_int(w,status.released);
	ipcbus_write_key(w,"timed_out");ipcbus_write_int(w,status.timed_out);
	ipcbus_write_key(w,"seq");ipcbus_write_int(w,status.sequence);
	ipcbus_write_map_end(w);
	return 0;
}

static int system_write_uptime(ipcbus_writer*w){
	system_uptime uptime;
	system_uptime_get(&uptime);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,uptime.sample_ns);
	ipcbus_write_key(w,"uptime_ns");ipcbus_write_int(w,uptime.uptime_ns);
	ipcbus_write_key(w,"idle_cpu_ns");
	if(uptime.have_idle_cpu)ipcbus_write_int(w,uptime.idle_cpu_ns);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return 0;
}

static void system_write_summary(ipcbus_writer*w,const system_snapshot_info*info,bool sampled){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,info->generation);
	if(sampled){
		ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,info->sample_ns);
	}
	ipcbus_write_key(w,"count");ipcbus_write_int(w,info->count);
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,info->bytes);
	ipcbus_write_map_end(w);
}

static int system_write_cpu_topology(ipcbus_writer*w){
	system_cpu*rows=NULL;
	system_snapshot_info info;
	int r=system_cpu_topology_get(&rows,&info);
	if(!r)system_write_summary(w,&info,false);
	free(rows);
	return r;
}

static int system_write_cpu_accounting(ipcbus_writer*w){
	system_accounting*rows=NULL;
	system_snapshot_info info;
	int r=system_cpu_accounting_get(&rows,&info);
	if(!r)system_write_summary(w,&info,true);
	free(rows);
	return r;
}

static int system_write_load(ipcbus_writer*w){
	system_load load;
	system_load_get(&load);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,load.sample_ns);
	ipcbus_write_key(w,"runnable");ipcbus_write_int(w,load.runnable);
	ipcbus_write_key(w,"tasks");ipcbus_write_int(w,load.tasks);
	ipcbus_write_key(w,"load1");
	if(load.have_load1)ipcbus_write_int(w,load.load1);else ipcbus_write_null(w);
	ipcbus_write_key(w,"load5");
	if(load.have_load5)ipcbus_write_int(w,load.load5);else ipcbus_write_null(w);
	ipcbus_write_key(w,"load15");
	if(load.have_load15)ipcbus_write_int(w,load.load15);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return 0;
}

static int system_write_filesystems(ipcbus_writer*w){
	system_filesystem*rows=NULL;
	system_snapshot_info info;
	int r=system_filesystems_get(&rows,&info);
	if(!r)system_write_summary(w,&info,false);
	free(rows);
	return r;
}

static int system_write_interrupts(ipcbus_writer*w){
	system_interrupt*rows=NULL;
	system_snapshot_info info;
	int r=system_interrupts_get(&rows,&info);
	if(!r)system_write_summary(w,&info,true);
	free(rows);
	return r;
}

static void system_poll_changes(void){
	system_cpu*cpus=NULL;
	system_filesystem*filesystems=NULL;
	system_interrupt*interrupts=NULL;
	system_snapshot_info info;
	if(!system_cpu_topology_get(&cpus,&info))free(cpus);
	if(!system_filesystems_get(&filesystems,&info))free(filesystems);
	if(!system_interrupts_get(&interrupts,&info))free(interrupts);
}

static int system_write_generation(ipcbus_writer*w){
	system_poll_changes();
	return ipcbus_write_int(w,system_generation());
}

static int system_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={
		"Identity","Memory","Uptime","CpuTopology","CpuAccounting","Load",
		"Filesystems","Interrupts","Generation","Capabilities","RebootTimeout",
		"AppReclaim",
	};
	static const char*const features[]={
		"memory_bytes","uptime_ns","runnable_tasks","filesystem_types",
		"interrupt_totals","scheduler_ticks","app_reclaim",
	};
	static const char*const methods[]={
		"Snapshot","Sysrq","CancelRebootTimeout","SetRebootTimeout",
	};
	static const char*const channels[]={"Changed","AppReclaimEvents"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"features");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(features);i++)ipcbus_write_string(w,features[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	return 0;
}

static int system_property_read(ipcbus_writer*w,void*data,unsigned int id){
	(void)data;
	int r;
	switch(id){
		case SYS_PROP_IDENTITY:r=system_write_identity(w);break;
		case SYS_PROP_MEMORY:r=system_write_memory(w);break;
		case SYS_PROP_UPTIME:r=system_write_uptime(w);break;
		case SYS_PROP_CPU_TOPOLOGY:r=system_write_cpu_topology(w);break;
		case SYS_PROP_CPU_ACCOUNTING:r=system_write_cpu_accounting(w);break;
		case SYS_PROP_LOAD:r=system_write_load(w);break;
		case SYS_PROP_FILESYSTEMS:r=system_write_filesystems(w);break;
		case SYS_PROP_INTERRUPTS:r=system_write_interrupts(w);break;
		case SYS_PROP_GENERATION:r=system_write_generation(w);break;
		case SYS_PROP_CAPABILITIES:r=system_write_capabilities(w);break;
		case SYS_PROP_REBOOT_TIMEOUT:
			r=ipcbus_write_int(w,(int64_t)kern_reboot_timeout_remaining_ms());
			break;
		case SYS_PROP_APP_RECLAIM:r=system_write_app_reclaim(w);break;
		default:r=EINVAL;break;
	}
	if(!r&&id!=SYS_PROP_APP_RECLAIM)system_schedule_sample(id);
	return r?:w->error;
}

static void system_write_hwirq(ipcbus_writer*w,uint64_t value){
	uint8_t raw[8];
	for(size_t i=0;i<sizeof(raw);i++)raw[i]=value>>(i*8);
	ipcbus_write_blob(w,raw,sizeof(raw));
}

static void system_write_cpu_row(ipcbus_writer*w,const system_cpu*row){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"cpu");ipcbus_write_int(w,row->cpu);
	ipcbus_write_key(w,"online");ipcbus_write_bool(w,row->online);
	ipcbus_write_key(w,"present");ipcbus_write_bool(w,row->present);
	ipcbus_write_key(w,"possible");ipcbus_write_bool(w,row->possible);
	ipcbus_write_key(w,"package");
	if(row->have_package)ipcbus_write_int(w,row->package);else ipcbus_write_null(w);
	ipcbus_write_key(w,"core");
	if(row->have_core)ipcbus_write_int(w,row->core);else ipcbus_write_null(w);
	ipcbus_write_key(w,"threads");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"model");ipcbus_write_string(w,row->model);
	ipcbus_write_key(w,"features");ipcbus_write_array_begin(w);
	for(size_t i=0;i<row->nfeatures;i++)ipcbus_write_string(w,row->features[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

static void system_write_accounting_row(ipcbus_writer*w,const system_accounting*row){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"cpu");ipcbus_write_int(w,row->cpu);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,row->sample_ns);
	ipcbus_write_key(w,"user_ns");
	if(row->have_user)ipcbus_write_int(w,row->user_ns);else ipcbus_write_null(w);
	ipcbus_write_key(w,"system_ns");
	if(row->have_system)ipcbus_write_int(w,row->system_ns);else ipcbus_write_null(w);
	ipcbus_write_key(w,"idle_ns");
	if(row->have_idle)ipcbus_write_int(w,row->idle_ns);else ipcbus_write_null(w);
	ipcbus_write_key(w,"irq_ns");
	if(row->have_irq)ipcbus_write_int(w,row->irq_ns);else ipcbus_write_null(w);
	ipcbus_write_key(w,"context_switches");
	if(row->have_switches)ipcbus_write_int(w,row->context_switches);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

static void system_write_filesystem_row(ipcbus_writer*w,const system_filesystem*row){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,row->name);
	ipcbus_write_key(w,"nodev");ipcbus_write_bool(w,row->nodev);
	ipcbus_write_map_end(w);
}

static void system_write_interrupt_row(
	ipcbus_writer*w,const system_interrupt*row,
	const uint64_t*ticks,size_t count
){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"irq");ipcbus_write_int(w,row->irq);
	ipcbus_write_key(w,"hwirq");system_write_hwirq(w,row->hwirq);
	ipcbus_write_key(w,"controller");ipcbus_write_string(w,row->controller);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,row->name);
	ipcbus_write_key(w,"enabled");ipcbus_write_bool(w,row->enabled);
	ipcbus_write_key(w,"counts");ipcbus_write_array_begin(w);
	for(size_t i=0;i<count&&i<IRQ_STAT_CPU_COUNT;i++)
		ipcbus_write_int(w,row->cpu_count[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"scheduler_ticks");ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++)ipcbus_write_int(w,ticks[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
}

typedef struct system_page{
	const char*property;
	uint64_t generation;
	char cursor[SYSTEM_FS_NAME_MAX];
	size_t limit;
	bool cursor_set;
	bool set;
}system_page;

static int system_page_request(ipcbus_kcall*call,system_page*page){
	ipcbus_view request=ipcbus_kcall_request(call);
	*page=(system_page){.property="",.limit=SYSTEM_PAGE_MAX};
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"property")&&strcmp(key,"generation")&&
			strcmp(key,"cursor")&&strcmp(key,"limit")))return -EINVAL;
	}
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),NULL);
	if(!property||!*property)return -EINVAL;
	page->property=property;
	ipcbus_view value=ipcbus_view_get(request,"limit");
	if(value.at&&!ipcbus_view_is_null(value)){
		int64_t limit;
		if(!ipcbus_view_int(value,&limit)||limit<1||limit>SYSTEM_PAGE_MAX)return -EINVAL;
		page->limit=(size_t)limit;
	}
	value=ipcbus_view_get(request,"generation");
	if(value.at&&!ipcbus_view_is_null(value)){
		int64_t generation;
		if(!ipcbus_view_int(value,&generation)||generation<0)return -EINVAL;
		page->generation=(uint64_t)generation;
		page->set=true;
	}
	value=ipcbus_view_get(request,"cursor");
	if(value.at&&!ipcbus_view_is_null(value)){
		if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
		int64_t generation;
		const char*id=ipcbus_view_string(ipcbus_view_get(value,"id"),NULL);
		if(!id||!*id||!ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation)||generation<0)
			return -EINVAL;
		page->generation=(uint64_t)generation;
		page->set=true;
		if(strlcpy(page->cursor,id,sizeof(page->cursor))>=sizeof(page->cursor))return -EINVAL;
		page->cursor_set=true;
	}
	return 0;
}

static bool system_property_known(const char*name){
	static const char*const properties[]={
		"Identity","Memory","Uptime","CpuTopology","CpuAccounting","Load",
		"Filesystems","Interrupts","Generation","Capabilities","RebootTimeout",
		"AppReclaim",
	};
	for(size_t i=0;i<ARRAYLEN(properties);i++)if(!strcmp(name,properties[i]))return true;
	return false;
}

static int system_snapshot(ipcbus_kcall*call,void*data){
	(void)data;
	system_page page;
	int r=system_page_request(call,&page);
	if(r)return r;
	if(!system_property_known(page.property))return -ENOENT;
	if(!strcmp(page.property,"Identity")||!strcmp(page.property,"Memory")||
		!strcmp(page.property,"Uptime")||!strcmp(page.property,"Load")||
		!strcmp(page.property,"Generation")||!strcmp(page.property,"Capabilities")||
		!strcmp(page.property,"RebootTimeout")||
		!strcmp(page.property,"AppReclaim"))
		return -EOPNOTSUPP;
	system_cpu*cpus=NULL;
	system_accounting*accounting=NULL;
	system_filesystem*filesystems=NULL;
	system_interrupt*interrupts=NULL;
	uint64_t*ticks=NULL;
	size_t tick_count=0;
	system_snapshot_info info;
	size_t count=0;
	if(!strcmp(page.property,"CpuTopology")){
		r=system_cpu_topology_get(&cpus,&info);
		count=info.count;
	}else if(!strcmp(page.property,"CpuAccounting")){
		r=system_cpu_accounting_get(&accounting,&info);
		count=info.count;
	}else if(!strcmp(page.property,"Filesystems")){
		r=system_filesystems_get(&filesystems,&info);
		count=info.count;
	}else{
		r=system_interrupts_get(&interrupts,&info);
		count=info.count;
	}
	if(r)goto done;
	if(interrupts){
		if(!(ticks=malloc(ARRAYLEN(cpus_virt_map)*sizeof(*ticks)))){r=ENOMEM;goto done;}
		tick_count=system_cpu_ticks(ticks,ARRAYLEN(cpus_virt_map));
	}
	if(page.set&&page.generation!=info.generation){r=EAGAIN;goto done;}
	size_t start=0;
	if(page.cursor_set){
		if(interrupts){
			unsigned long irq=strtoul(page.cursor,NULL,10);
			for(;start<count&&interrupts[start].irq<=irq;start++);
		}else if(filesystems){
			for(;start<count&&strcmp(filesystems[start].name,page.cursor)<=0;start++);
		}else start=MIN((size_t)strtoull(page.cursor,NULL,10),count);
	}
	ipcbus_writer out;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"property");ipcbus_write_string(&out,page.property);
	ipcbus_write_key(&out,"generation");ipcbus_write_int(&out,info.generation);
	ipcbus_write_key(&out,"sample_ns");ipcbus_write_int(&out,info.sample_ns);
	ipcbus_write_key(&out,"count");ipcbus_write_int(&out,info.count);
	ipcbus_write_key(&out,"entries");ipcbus_write_array_begin(&out);
	size_t written=0;
	for(size_t i=start;i<count&&written<page.limit;i++,written++){
		if(cpus)system_write_cpu_row(&out,&cpus[i]);
		else if(accounting)system_write_accounting_row(&out,&accounting[i]);
		else if(filesystems)system_write_filesystem_row(&out,&filesystems[i]);
		else system_write_interrupt_row(&out,&interrupts[i],ticks,tick_count);
	}
	ipcbus_write_array_end(&out);
	ipcbus_write_key(&out,"next");
	if(start+written<count&&written){
		ipcbus_write_map_begin(&out);
		ipcbus_write_key(&out,"generation");ipcbus_write_int(&out,info.generation);
		ipcbus_write_key(&out,"id");
		char id[SYSTEM_FS_NAME_MAX];
		if(interrupts)snprintf(id,sizeof(id),"%u",interrupts[start+written-1].irq);
		else if(filesystems)snprintf(id,sizeof(id),"%s",filesystems[start+written-1].name);
		else snprintf(id,sizeof(id),"%zu",start+written);
		ipcbus_write_string(&out,id);
		ipcbus_write_map_end(&out);
	}else ipcbus_write_null(&out);
	ipcbus_write_map_end(&out);
	const void*reply_data;
	size_t reply_len;
	r=ipcbus_writer_finish(&out,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply(call,reply_data,reply_len);
	ipcbus_writer_fini(&out);
done:
	free(cpus);free(accounting);free(filesystems);free(interrupts);free(ticks);
	return r?-r:(int)count;
}

static int system_sysrq(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*key=NULL;
	size_t len=0;
	(void)data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||
	   !(key=ipcbus_view_string(ipcbus_view_get(request,"key"),&len))||len!=1)
		return -EINVAL;
	int r=kern_sysrq_invoke(key[0]);
	return r?-r:0;
}

/* Turns off the reboot_timeout= deadline once userspace takes over. */
static int system_cancel_reboot_timeout(ipcbus_kcall*call,void*data){
	(void)call;
	(void)data;
	int r=kern_reboot_timeout_cancel();
	return r?-r:0;
}

/* Moves the reboot_timeout= deadline to {"seconds": N} after boot. */
static int system_set_reboot_timeout(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t seconds;
	(void)data;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request)!=1||
	   !ipcbus_view_int(ipcbus_view_get(request,"seconds"),&seconds)||
	   seconds<=0||seconds>UINT_MAX)
		return -EINVAL;
	int r=kern_reboot_timeout_set((unsigned)seconds);
	return r?-r:0;
}

static const kobject_bus_property system_properties[]={
#define PROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.get=system_property_read,.lazy=true,.suppress_same=true}
	PROP("Identity",MAP,SYS_PROP_IDENTITY),PROP("Memory",MAP,SYS_PROP_MEMORY),
	PROP("Uptime",MAP,SYS_PROP_UPTIME),PROP("CpuTopology",MAP,SYS_PROP_CPU_TOPOLOGY),
	PROP("CpuAccounting",MAP,SYS_PROP_CPU_ACCOUNTING),PROP("Load",MAP,SYS_PROP_LOAD),
	PROP("Filesystems",MAP,SYS_PROP_FILESYSTEMS),PROP("Interrupts",MAP,SYS_PROP_INTERRUPTS),
	PROP("Generation",INTEGER,SYS_PROP_GENERATION),PROP("Capabilities",MAP,SYS_PROP_CAPABILITIES),
	PROP("RebootTimeout",INTEGER,SYS_PROP_REBOOT_TIMEOUT),
	PROP("AppReclaim",MAP,SYS_PROP_APP_RECLAIM),
};
static const kobject_bus_method system_methods[]={
	{.name="Snapshot",.call=system_snapshot,.mode=0555,.group=0},
	{.name=APP_CPU_METHOD,.call=app_cpu_time_call,.mode=0500,.group=0,.flags=IPCBUS_REG_SECRET},
	{.name="Sysrq",.call=system_sysrq,.mode=0500,.group=0},
	{.name="CancelRebootTimeout",.call=system_cancel_reboot_timeout,.mode=0500,.group=0},
	{.name="SetRebootTimeout",.call=system_set_reboot_timeout,.mode=0500,.group=0},
	{.name="Suspend",.call=system_suspend,.mode=0500,.group=0},
};
static const kobject_bus_desc system_desc={
	.properties=system_properties,.nproperties=ARRAY_SIZE(system_properties),
	.methods=system_methods,.nmethods=ARRAY_SIZE(system_methods),
};

#ifdef CONFIG_SELFTEST
static unsigned system_app_reclaim_property_refreshes;

unsigned system_app_reclaim_test_refreshes(void){
	return __atomic_load_n(&system_app_reclaim_property_refreshes,__ATOMIC_RELAXED);
}
#endif

static void system_app_reclaim_state_notify(const mm_lmk_status*status){
	(void)status;
	if(system_bus&&kobject_bus_listening(system_bus,SYS_PROP_APP_RECLAIM)){
	#ifdef CONFIG_SELFTEST
		__atomic_add_fetch(&system_app_reclaim_property_refreshes,1,__ATOMIC_RELAXED);
	#endif
		(void)kobject_bus_update(system_bus,SYS_PROP_APP_RECLAIM);
	}
}

static void system_app_reclaim_event_notify(
	const mm_lmk_status*status,const char*kind
){
	/* Events are hints; subscribers read AppReclaim and compare its seq. */
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!system_app_reclaim_events||!status||!kind||
		!ipcbus_kchannel_listening(system_app_reclaim_events))return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"seq");ipcbus_write_int(&w,status->sequence);
	ipcbus_write_key(&w,"episode");ipcbus_write_int(&w,status->episode);
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,kind);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send(system_app_reclaim_events,data,length);
	ipcbus_writer_fini(&w);
}

static void system_sample_workfn(work_struct*work){
	(void)work;
	if(!system_bus)return;
	bool pending=false;
	for(size_t i=0;i<ARRAY_SIZE(system_properties);i++){
		if(system_properties[i].id==SYS_PROP_APP_RECLAIM)continue;
		if(!kobject_bus_listening(system_bus,system_properties[i].id))continue;
		(void)kobject_bus_update(system_bus,system_properties[i].id);
		pending=true;
	}
	if(pending)queue_delayed_work(system_wq,&system_sample_work,1000);
}

static void system_objects_init(void){
	int r=kobject_bus_register(SYSTEM_PATH,&system_desc,NULL,&system_bus);
	if(r){
		log_error("system objects: %s",strerror(r));
		system_bus=NULL;
	}
	if(system_bus){
		r=ipcbus_kchannel_create_mode(
			SYSTEM_PATH,"AppReclaimEvents",0444,&system_app_reclaim_events
		);
		if(r)log_error("system AppReclaim events: %s",strerror(r));
	}
	mm_lmk_bind_publishers(system_app_reclaim_state_notify,system_app_reclaim_event_notify);
}
REGISTER_TASK_INIT(system_objects_init);
