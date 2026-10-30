/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include<kernel/ns/time.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/task/cgroup.h>

int proc_check_dumpable(const proc_node*n){
	mm_struct*mm;
	bool deny;
	if(n->kind!=PROC_PID_MEM&&n->kind!=PROC_PID_REGS)return 0;
	if(!(mm=task_mm_get(n->pid)))return ESRCH;
	deny=__atomic_load_n(&mm->nondumpable,__ATOMIC_RELAXED);
	mm_unref(mm);
	return deny?EACCES:0;
}

static int build_task_cmdline(text_buffer*b,pid_t pid){
	size_t needed=0,actual=0;
	int r;
	for(unsigned attempt=0;attempt<4;attempt++){
		if(unlikely((r=task_cmdline_copy(pid,NULL,0,&needed))!=0))return r;
		CHKRET(text_reserve(b,needed));
		r=task_cmdline_copy(pid,b->data+b->len,needed,&actual);
		if(r==ENOSPC)continue;
		if(unlikely(r!=0))return r;
		b->len+=actual,b->data[b->len]=0;
		return 0;
	}
	RET(EAGAIN);
}

static char task_state_char(task_state state){
	switch(state){
		case TASK_RUNNING:case TASK_READY:return 'R';
		case TASK_UNINTERRUPT:return 'D';
		case TASK_SLEEP:return 'S';
		case TASK_STOPPED:return 'T';
		case TASK_ZOMBIE:return 'Z';
		case TASK_DEAD:return 'X';
		case TASK_NEW:return 'I';
		default:return '?';
	}
}

/* The registers saved when the task last entered the kernel from user mode. */
static int build_task_registers(text_buffer*b,pid_t pid){
	cpu_context ctx;
	// written only for the contexts this build knows
	(void)b;
	CHKRET(task_user_frame_copy(pid,&ctx));
#if defined(HAVE_cpu_context_aarch64)
	if(ctx.arch==ARCH_ARM64){
		const cpu_context_aarch64*cpu=&ctx.arm64;
		for(unsigned i=0;i<31;i++)
			CHKRET(text_printf(b,"x%-2u %016llx%s",i,(unsigned long long)cpu->gregs[i],i%4==3?"\n":"  "));
		return text_printf(
			b,"\nsp  %016llx  pc  %016llx  pstate %08llx\nesr %016llx  far %016llx\n",
			(unsigned long long)cpu->sp,(unsigned long long)cpu->elr,(unsigned long long)cpu->spsr,
			(unsigned long long)cpu->esr,(unsigned long long)cpu->far
		);
	}
#endif
	RET(ENOTSUP);
}

int read_task_memory(const proc_node*n,off_t pos,void*buffer,size_t count,size_t*copied){
	mm_struct*mm;
	size_t done=0;
	*copied=0;
	if(!(mm=task_mm_get(n->pid)))RET(ESRCH);
	/* Copy page by page so a readable prefix is returned before a hole. */
	while(done<count){
		uintn_t address=(uintn_t)pos+done;
		size_t chunk=MIN(count-done,PAGE_SIZE-(address&(PAGE_SIZE-1)));
		if(mm_copy_from_user(mm,(uint8_t*)buffer+done,address,chunk))break;
		done+=chunk;
	}
	mm_unref(mm);
	*copied=done;
	return done||!count?0:EIO;
}

typedef struct proc_map_area{
	uintn_t start;
	uintn_t end;
	uint32_t prot;
	uint32_t flags;
	off_t offset;
	file*backing;
}proc_map_area;

/*
 * The task's regions as Linux lists them, so a profiler can tell which file
 * a sampled address lies in. The regions are copied, holding their files,
 * under the address space's lock; the paths are looked up after it.
 */
static int build_task_maps(text_buffer*b,pid_t pid){
	proc_map_area*areas=NULL;
	size_t count=0,capacity=0;
	mm_struct*mm;
	list*l;
	int r=0;
	if(!(mm=task_mm_get(pid)))RET(ESRCH);
	for(;;){
		size_t wanted=0;
		spinlock_lock(&mm->lock);
		if((l=list_first(mm->areas)))do wanted++;while((l=list_next(l)));
		if(wanted<=capacity){
			count=0;
			if((l=list_first(mm->areas)))do{
				container_val(area,l,vm_area,node);
				areas[count++]=(proc_map_area){
					area->start,area->end,area->prot,area->flags,area->offset,
					area->backing?file_ref(area->backing):NULL,
				};
			}while((l=list_next(l)));
			spinlock_unlock(&mm->lock);
			break;
		}
		spinlock_unlock(&mm->lock);
		free(areas);
		capacity=wanted+8U;
		if(!(areas=malloc(capacity*sizeof(*areas)))){
			mm_unref(mm);
			RET(ENOMEM);
		}
	}
	mm_unref(mm);
	for(size_t index=0;index<count;index++){
		const proc_map_area*area=&areas[index];
		char path[FILE_PATH_MAX]="";
		if(area->backing&&!file_get_path(area->backing,path,sizeof(path)))path[0]=0;
		if(!r)r=text_printf(
			b,"%08llx-%08llx %c%c%c%c %08llx 00:00 0 %s\n",
			(unsigned long long)area->start,(unsigned long long)area->end,
			area->prot&VM_READ?'r':'-',area->prot&VM_WRITE?'w':'-',area->prot&VM_EXEC?'x':'-',
			area->flags&VM_SHARED?'s':'p',(unsigned long long)area->offset,path
		);
		if(area->backing)file_unref(area->backing);
	}
	free(areas);
	return r;
}

int build_task_text(text_buffer*b,const proc_node*n){
	task_info_snapshot info;
	const char*name;
	char state;
	int r=0;
	if(unlikely(task_info_get(n->pid,&info)!=0))RET(ENOENT);
	name=info.name;
	state=task_state_char(info.state);
	switch(n->kind){
		case PROC_PID_CMDLINE:
			r=build_task_cmdline(b,n->pid);
			break;
		case PROC_PID_COMM:
			r=text_printf(b,"%s\n",name);
			break;
		case PROC_PID_STAT:
			/*
			 * Linux field order, all 52 of them: 14 utime and 15 stime in
			 * USER_HZ ticks, 18 priority, 24 the resident set in pages.
			 * Process monitors index these positions, so the padding
			 * zeros have to keep them where they belong.
			 */
			r=text_printf(
				b,
				"%d (%s) %c %d %d %d 0 -1 0 0 0 0 0 "
				"%"FMT_U64" 0 0 0 %d 0 1 0 0 0 "
				"%"FMT_U64" 0 "
				"0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
				(int)info.pid,name,state,(int)info.ppid,(int)info.pgid,(int)info.sid,
				(unsigned long long)(info.runtime_ms/10U),info.priority,
				(unsigned long long)info.rss_pages
			);
			break;
		case PROC_PID_STATUS:
			r=text_printf(
				b,"Name:\t%s\nState:\t%c (%s)\nTgid:\t%d\nNgid:\t0\n"
				"Pid:\t%d\nPPid:\t%d\nTracerPid:\t0\n"
				"Uid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n"
				"FDSize:\t64\nGroups:",name,state,
				task_state_to_str(info.state,"unknown"),(int)info.pid,
				(int)info.pid,(int)info.ppid,(unsigned)info.uid,
				(unsigned)info.euid,(unsigned)info.suid,(unsigned)info.euid,
				(unsigned)info.gid,(unsigned)info.egid,(unsigned)info.sgid,
				(unsigned)info.egid
			);
			for(uint32_t i=0;!r&&i<info.ngroups;i++)
				r=text_printf(b,"%s%u",i?"\t":"\t",(unsigned)info.groups[i]);
			if(!r)r=text_printf(
				b,"\nVmRSS:\t%"FMT_U64" kB\nNStgid:\t%d\nNSpid:\t%d\n"
				"NSpgid:\t%d\nNSsid:\t%d\nThreads:\t1\n",
				(unsigned long long)(info.rss_pages*(PAGE_SIZE/1024U)),
				(int)info.pid,(int)info.pid,(int)info.pgid,(int)info.sid
			);
			break;
		case PROC_PID_REGS:r=build_task_registers(b,n->pid);break;
		case PROC_PID_MAPS:r=build_task_maps(b,n->pid);break;
		case PROC_PID_CGROUP:{
			// cgroup2 alone, as hierarchy 0
			char path[FILE_PATH_MAX];
			task*t=task_find_get(n->pid);
			if(!t)RET(ENOENT);
			r=cgroup_task_path(t,path,sizeof(path));
			task_put(t);
			if(!r)r=text_printf(b,"0::%s\n",path);
		}break;
		case PROC_PID_TIMENS_OFFSETS:{
			time_namespace*ns;
			time_offset monotonic,boottime;
			task*t=task_find_get(n->pid);
			if(!t)RET(ENOENT);
			ns=time_ns_for_children(t);
			task_put(t);
			if(!ns)RET(ENOENT);
			r=time_ns_offset(ns,CLOCK_MONOTONIC,&monotonic);
			if(!r)r=time_ns_offset(ns,CLOCK_BOOTTIME,&boottime);
			ns_put(&ns->ns);
			if(!r)r=text_printf(b,"%-10s %10lld %9lld\n",
				"monotonic",(long long)monotonic.sec,
				(long long)monotonic.nsec);
			if(!r)r=text_printf(b,"%-10s %10lld %9lld\n",
				"boottime",(long long)boottime.sec,
				(long long)boottime.nsec);
		}break;
		case PROC_PID_MOUNTS:r=build_mounts(b,false);break;
		case PROC_PID_MOUNTINFO:r=build_mounts(b,true);break;
		default:r=EISDIR;break;
	}
	return r;
}

static uint64_t proc_pci_resource_start(const struct pci_resource*r){
	uint64_t flags=0;
	if(!r||!r->size)return 0;
	if(r->flags&PCI_RESOURCE_IO)flags|=LINUX_PCI_BAR_IO;
	if(r->flags&PCI_RESOURCE_MEM64)flags|=LINUX_PCI_BAR_MEM64;
	if(r->flags&PCI_RESOURCE_PREFETCH)flags|=LINUX_PCI_BAR_PREFETCH;
	return r->bus_addr|flags;
}

static int append_pci_device(text_buffer*b,const pci_dev*dev){
	if(unlikely(!dev||!dev->bus))RET(EINVAL);
	CHKRET(text_printf(b,"%02x%02x\t%04x%04x\t%x",dev->bus->number,dev->devfn,dev->vendor,dev->device,dev->irq<0?0:dev->irq));
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++)CHKRET(
		text_printf(b,"\t%16llx",(unsigned long long)proc_pci_resource_start(&dev->resource[i]))
	);
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++)CHKRET(text_printf(b,"\t%16llx",(unsigned long long)dev->resource[i].size));
	CHKRET(text_printf(b,"\t%s\n",dev->driver&&dev->driver->name?dev->driver->name:""));
	return 0;
}

int build_pci_devices(text_buffer*b){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))CHKRET(append_pci_device(b,dev));
	return 0;
}
