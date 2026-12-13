/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include<mmu.h>
#include<kernel/ns/time.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/task.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/fd.h>
#include<kernel/task/signal.h>
#include"../../../task/signal/signal-group.h"
#include<kernel/ns/capable.h>

static int task_mems_text(
	pid_t pid,char*hex,size_t hex_size,char*list,size_t list_size
){
	nodemask_t mask;
	task*t=task_find_get(pid);
	if(!t)RET(ENOENT);
	int r=cgroup_task_mems_allowed(t,&mask);
	task_put(t);
	if(r)RET(r);
	unsigned groups=(NUMA_MAX_NODES+31U)/32U;
	size_t used=0;
	for(unsigned group=groups;group--;){
		uint32_t value=0;
		for(unsigned bit=0;bit<32;bit++){
			unsigned node=group*32U+bit;
			if(nodemask_test(&mask,node))value|=1U<<bit;
		}
		int n=snprintf(hex+used,hex_size>used?hex_size-used:0,
			group==groups-1?"%08x":",%08x",value);
		if(n<0)RET(EINVAL);
		used+=(size_t)n;
	}
	if(used>=hex_size)RET(ENAMETOOLONG);
	size_t len=nodemask_format_list(&mask,list,list_size);
	if(len>=list_size)RET(ENAMETOOLONG);
	return 0;
}

int proc_check_dumpable(const proc_node*n){
	if(n->kind!=PROC_PID_MEM&&
		n->kind!=PROC_PID_MAPS&&n->kind!=PROC_PID_NUMA_MAPS&&n->kind!=PROC_PID_ENVIRON)return 0;
	return n->task&&n->mm?0:ESRCH;
}

static uint64_t task_start_boottime_ns(uint64_t start_ns){
	time_namespace*ns;
	time_offset offset={0};
	uint64_t delta;
	if(!(ns=time_ns_current()))return start_ns;
	(void)time_ns_offset(ns,CLOCK_BOOTTIME,&offset);
	ns_put(&ns->ns);
	if(offset.sec>=0){
		delta=(uint64_t)offset.sec*UINT64_C(1000000000);
		if(UINT64_MAX-delta<(uint64_t)offset.nsec)return UINT64_MAX;
		delta+=(uint64_t)offset.nsec;
		return UINT64_MAX-start_ns<delta?UINT64_MAX:start_ns+delta;
	}
	delta=(uint64_t)(-(offset.sec+1))+1U;
	delta*=UINT64_C(1000000000);
	if(delta<(uint64_t)offset.nsec)delta=0;
	else delta-=(uint64_t)offset.nsec;
	return start_ns<delta?0:start_ns-delta;
}

static int build_task_cmdline(text_buffer*b,task*t){
	pid_t pid;
	size_t needed=0,actual=0;
	int r;
	if(!t)RET(ENOENT);
	pid=task_get_pid(t);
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

static const char*task_linux_state_text(task_state state){
	switch(state){
		case TASK_RUNNING:case TASK_READY:return "running";
		case TASK_UNINTERRUPT:return "disk sleep";
		case TASK_SLEEP:return "sleeping";
		case TASK_STOPPED:return "stopped";
		case TASK_ZOMBIE:return "zombie";
		case TASK_DEAD:return "dead";
		case TASK_NEW:return "idle";
		default:return "unknown";
	}
}

static void task_signal_masks(task*t,uint64_t*pending,uint64_t*blocked,
	uint64_t*ignored,uint64_t*caught,uint64_t*shared){
	signal_handlers*handlers;
	uintn_t flags;
	if(pending)*pending=0;
	if(blocked)*blocked=0;
	if(ignored)*ignored=0;
	if(caught)*caught=0;
	if(shared)*shared=0;
	if(!t||!t->signals)return;
	flags=spinlock_lock_irqsave(&t->signals->lock);
	if(pending)*pending=t->signals->pending;
	if(blocked)*blocked=t->signals->blocked;
	spinlock_unlock_irqrestore(&t->signals->lock,flags);
	if(shared&&t->group)*shared=signal_group_pending_mask(t->group,~0ULL,0);
	handlers=signal_state_handlers_get(t->signals);
	if(!handlers)return;
	spinlock_lock(&handlers->lock);
	for(unsigned sig=1;sig<=NSIG;sig++){
		uint64_t bit=sigmask(sig);
		if(handlers->action[sig-1].handler==SIG_IGN){
			if(ignored)*ignored|=bit;
		}else if(handlers->action[sig-1].handler!=SIG_DFL){
			if(caught)*caught|=bit;
		}
	}
	spinlock_unlock(&handlers->lock);
	signal_state_handlers_put(handlers);
}

int read_task_memory(const proc_node*n,off_t pos,void*buffer,size_t count,size_t*copied){
	mm_struct*mm;
	size_t done=0;
	*copied=0;
	if(!n)RET(EINVAL);
	if(!n->mm||!mm_ref(n->mm))return 0;
	mm=n->mm;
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

int write_task_memory(const proc_node*n,off_t pos,const void*buffer,size_t count,size_t*copied){
	mm_struct*mm;
	size_t done=0;
	if(!copied||(!buffer&&count)||pos<0)RET(EINVAL);
	*copied=0;
	if(!n)RET(EINVAL);
	if(!n->mm||!mm_ref(n->mm))return 0;
	mm=n->mm;
	while(done<count){
		uintn_t address=(uintn_t)pos+done;
		size_t chunk=MIN(count-done,PAGE_SIZE-(address&(PAGE_SIZE-1)));
		if(mm_copy_to_user(mm,address,(const uint8_t*)buffer+done,chunk))break;
		done+=chunk;
	}
	mm_unref(mm);
	*copied=done;
	return done||!count?0:EIO;
}

/*
 * The task's regions as Linux lists them, so a profiler can tell which file
 * a sampled address lies in. The shared task view copies the regions with
 * their files under the address space's lock, and looks the paths up after.
 */
static int build_task_maps(text_buffer*b,const proc_node*n,task*t){
	task_map_record*rows=NULL;
	size_t count=0;
	uint64_t generation=0;
	mm_struct*mm;
	int r=0;
	if(!t)RET(ENOENT);
	if(!(mm=n->mm)||!mm_ref(mm))return 0;
	r=task_maps_snapshot_mm(mm,&rows,&count,&generation);
	mm_unref(mm);
	if(r)RET(r);
	for(size_t index=0;index<count;index++){
		const task_map_record*area=&rows[index];
		const char*label=NULL;
		size_t line_start=b->len;
		if(!area->path[0]&&area->brk_end>area->brk_start&&
			area->start<area->brk_end&&area->end>area->brk_start)
			label="[heap]";
		else if(!area->path[0]&&area->start_stack&&
			area->start<=area->start_stack&&area->end>=area->start_stack)
			label="[stack]";
		if(!r)r=text_printf(
			b,"%08llx-%08llx %c%c%c%c %08llx %02x:%02x %llu ",
			(unsigned long long)area->start,
			(unsigned long long)area->end,
			area->prot&VM_READ?'r':'-',area->prot&VM_WRITE?'w':'-',area->prot&VM_EXEC?'x':'-',
			area->flags&VM_SHARED?'s':'p',(unsigned long long)area->offset,
			major(area->dev),minor(area->dev),(unsigned long long)area->ino
		);
		if(!r&&(area->path[0]||label)){
			while(b->len-line_start<72)r=text_append(b," ",1);
			if(!r)r=text_append(b," ",1);
			if(!r)r=text_puts(b,area->path[0]?area->path:label);
		}
		if(!r)r=text_append(b,"\n",1);
	}
	task_maps_rows_free(rows);
	(void)generation;
	return r;
}

static int build_task_environment(text_buffer*b,const proc_node*n,task*t){
	(void)t;
	if(!n||!n->environment||!n->mm||!mm_ref(n->mm))return 0;
	mm_unref(n->mm);
	CHKRET(text_append(b,n->environment->data,n->environment->length));
	return 0;
}

static pid_t task_id_in_ns(pid_t pid,pid_namespace*ns){
	task*t;
	pid_t value;
	if(pid<=0||!(t=task_find_get(pid)))return 0;
	value=(pid_t)task_tgid_nr(t,ns);
	task_put(t);
	return value;
}

typedef struct task_mm_stats{
	uint64_t vsize_pages,rss_pages,rss_anon,rss_file,rss_shmem;
	uint64_t vm_lck_pages,vm_pin_pages,vm_data_pages,vm_stk_pages;
	uint64_t vm_exe_pages,vm_lib_pages,swap_pages;
	uint64_t hiwater_vm_pages,hiwater_rss_pages;
	uintn_t start_code,end_code,start_stack,start_data,end_data;
	uintn_t start_brk,end_brk,arg_start,arg_end,env_start,env_end;
}task_mm_stats;

/* Snapshot the loader bounds and live mappings while holding the mm lock. */
static void task_mm_stats_get(task*t,task_mm_stats*out){
	mm_struct*mm;
	if(!out)return;
	memzero(out,sizeof(*out));
	if(!(mm=task_mm_ref(t)))return;
	spinlock_lock(&mm->lock);
	out->swap_pages=mm->swapped_pages;
	out->start_code=mm->start_code;
	out->end_code=mm->end_code;
	out->start_data=mm->start_data;
	out->end_data=mm->end_data;
	out->start_stack=mm->start_stack;
	out->start_brk=mm->brk_start;
	out->end_brk=mm->brk_end;
	out->arg_start=mm->arg_start;
	out->arg_end=mm->arg_end;
	out->env_start=mm->env_start;
	out->env_end=mm->env_end;
	out->hiwater_vm_pages=mm->hiwater_vm;
	out->hiwater_rss_pages=mm->hiwater_rss;
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		uint64_t pages=(area->end-area->start)/PAGE_SIZE;
		if(!pages)continue;
		out->vsize_pages+=pages;
		if(has_bit(area->prot,VM_EXEC)&&!has_bit(area->prot,VM_WRITE)&&
			!has_bit(area->flags,VM_GROWSDOWN)){
			uintn_t text_start=MAX(area->start,round_down(mm->start_code,PAGE_SIZE));
			uintn_t text_end=MIN(area->end,round_up(mm->end_code,PAGE_SIZE));
			uint64_t text_pages=text_end>text_start?
				(text_end-text_start)/PAGE_SIZE:0;
			out->vm_exe_pages+=MIN(text_pages,pages);
			out->vm_lib_pages+=pages-MIN(text_pages,pages);
		}
		if(has_bit(area->prot,VM_WRITE)&&!has_bit(area->prot,VM_EXEC)&&
			!has_bit(area->flags,VM_SHARED)&&
			!has_bit(area->flags,VM_GROWSDOWN)){
			out->vm_data_pages+=pages;
		}
		if(has_bit(area->flags,VM_LOCKED))out->vm_lck_pages+=pages;
		if(has_bit(area->flags,VM_PINNED))out->vm_pin_pages+=pages;
		if(has_bit(area->flags,VM_GROWSDOWN))
			out->vm_stk_pages+=pages;
		for(uintn_t va=area->start;va<area->end;va+=PAGE_SIZE){
			uint8_t level=0;
			table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
			if(!d||!d->valid||level!=MMU_LAST_LEVEL)continue;
			out->rss_pages++;
			if(has_bit(area->flags,VM_ANON))out->rss_anon++;
			else if(area->backing&&shmem_file_is(area->backing))out->rss_shmem++;
			else out->rss_file++;
		}
	}
	if(out->vsize_pages>mm->hiwater_vm)mm->hiwater_vm=out->vsize_pages;
	if(out->rss_pages>mm->hiwater_rss)mm->hiwater_rss=out->rss_pages;
	if(out->vsize_pages>out->hiwater_vm_pages)
		out->hiwater_vm_pages=out->vsize_pages;
	if(out->rss_pages>out->hiwater_rss_pages)
		out->hiwater_rss_pages=out->rss_pages;
	spinlock_unlock(&mm->lock);
	mm_unref(mm);
}

static int append_task_name(text_buffer*b,const char*name,bool escape){
	if(!escape)return text_puts(b,name);
	for(const unsigned char*at=(const unsigned char*)name;*at;at++){
		switch(*at){
		case '\\':CHKRET(text_puts(b,"\\\\"));break;
		case '\n':CHKRET(text_puts(b,"\\n"));break;
		default:CHKRET(text_append(b,at,1));
		}
	}
	return 0;
}

/* Linux lists IDs from the proc mount namespace down to the active one. */
static int append_ns_chain(
	text_buffer*b,const char*field,task*t,pid_namespace*mount_ns,bool thread
){
	pid_namespace*chain[PID_NS_MAX];
	pid_namespace*active=NULL,*ns;
	uint32_t value;
	size_t count=0;
	int result;
	if(!t||!mount_ns||!(active=pid_ns_active_get(t))||
		!pid_ns_is_descendant(active,mount_ns)){
		pid_ns_put(active);
		return text_printf(b,"%s:\t0\n",field);
	}
	for(ns=active;ns;ns=ns->parent){
		if(unlikely(count>=ARRAYLEN(chain))){
			pid_ns_put(active);
			return EOVERFLOW;
		}
		chain[count++]=ns;
		if(ns==mount_ns)break;
	}
	if(unlikely(chain[count-1]!=mount_ns)){
		pid_ns_put(active);
		return EOVERFLOW;
	}
	if((result=text_printf(b,"%s:\t",field))!=0)goto out;
	while(count){
		ns=chain[--count];
		value=thread?task_pid_nr(t,ns):task_tgid_nr(t,ns);
		if((result=text_printf(b,"%u",(unsigned)value))!=0)goto out;
		if(count&&(result=text_puts(b,"\t"))!=0)goto out;
	}
	result=text_puts(b,"\n");
out:
	pid_ns_put(active);
	return result;
}

int build_task_text(text_buffer*b,const proc_node*n){
	task_info_snapshot info;
	pid_namespace*mount_ns=n?n->pid_ns:NULL;
	task*group=NULL,*session=NULL,*t;
	const char*name;
	char state,comm[TASK_COMM_LEN];
	pid_t pid,visible_pid,visible_tgid,visible_ppid,visible_pgid,visible_sid;
	int r=0;
	if(unlikely(!(t=proc_task_get(n))))
		RET(n->kind==PROC_PID_TIMENS_OFFSETS?ESRCH:ENOENT);
	pid=task_get_pid(t);
	if(unlikely(task_info_get(pid,&info)!=0)){
		task_put(t);
		RET(n->kind==PROC_PID_TIMENS_OFFSETS?ESRCH:ENOENT);
	}
	name=info.name;
	strlcpy(comm,name,sizeof(comm));
	state=task_state_char(info.state);
	visible_pid=(pid_t)task_pid_nr(t,mount_ns);
	visible_tgid=(pid_t)task_tgid_nr(t,mount_ns);
	visible_ppid=task_id_in_ns(info.ppid,mount_ns);
	visible_pgid=task_id_in_ns(info.pgid,mount_ns);
	visible_sid=task_id_in_ns(info.sid,mount_ns);
	switch(n->kind){
		case PROC_PID_CMDLINE:
			r=build_task_cmdline(b,t);
			break;
		case PROC_PID_COMM:
			r=text_printf(b,"%.*s\n",TASK_COMM_LEN-1,name);
			break;
		case PROC_PID_STAT:
			/*
			 * Linux field order, all 52 of them: 14 utime and 15 stime in
			 * USER_HZ ticks, 18 priority, 24 the resident set in pages.
			 * Process monitors index these positions, so the padding
			 * zeros have to keep them where they belong.
			 */
			unsigned wait_status=0;
			int64_t fields[53]={0};
			uint64_t sig_pending=0,sig_blocked=0,sig_ignored=0,sig_caught=0;
			uint64_t start_ns;
			task_mm_stats mmstats;
			bool permitted=task_ptrace_may_access(t,TASK_PTRACE_FSCREDS);
			if(info.group_exited)
				wait_status=info.group_exit_signal?
					(unsigned)(info.group_exit_signal&0x7f):
					(unsigned)(info.group_exit_code&0xff)<<8;
			else
				wait_status=info.exit_signal?
					(unsigned)(info.exit_signal&0x7f):
					(unsigned)(info.exit_code&0xff)<<8;
			task_signal_masks(t,&sig_pending,&sig_blocked,&sig_ignored,&sig_caught,NULL);
			task_mm_stats_get(t,&mmstats);
			start_ns=task_start_boottime_ns(info.start_ns);
			fields[4]=visible_ppid,fields[5]=visible_pgid,fields[6]=visible_sid;
			fields[9]=(int64_t)info.flags;
			fields[14]=(int64_t)(info.utime_ms/10U);
			fields[15]=(int64_t)(info.stime_ms/10U);
			fields[18]=info.nice_value+20,fields[19]=info.nice_value;
			fields[20]=task_thread_count(info.pid);
			fields[22]=(int64_t)(start_ns/10000000ULL);
			fields[23]=(int64_t)(mmstats.vsize_pages*PAGE_SIZE);
			fields[24]=(int64_t)mmstats.rss_pages;
			fields[25]=(int64_t)info.rss_limit;
			fields[8]=-1;
			fields[26]=t->mm?(permitted?(int64_t)mmstats.start_code:1):0;
			fields[27]=t->mm?(permitted?(int64_t)mmstats.end_code:1):0;
			fields[28]=permitted?(int64_t)mmstats.start_stack:0;
			fields[31]=(int64_t)(sig_pending&0x7fffffffU);
			fields[32]=(int64_t)(sig_blocked&0x7fffffffU);
			fields[33]=(int64_t)(sig_ignored&0x7fffffffU);
			fields[34]=(int64_t)(sig_caught&0x7fffffffU);
			fields[38]=info.exit_signal;
			fields[39]=info.cpu<0?0:info.cpu;
			/* This scheduler has no RT priority or guest-time accounting. */
			fields[40]=0;
			fields[41]=info.sched_policy;
			fields[43]=0;
			if(permitted&&t->mm){
				fields[45]=(int64_t)mmstats.start_data;
				fields[46]=(int64_t)mmstats.end_data;
				fields[47]=(int64_t)mmstats.start_brk;
				fields[48]=(int64_t)mmstats.arg_start;
				fields[49]=(int64_t)mmstats.arg_end;
				fields[50]=(int64_t)mmstats.env_start;
				fields[51]=(int64_t)mmstats.env_end;
			}
			fields[52]=permitted?wait_status:0;
			r=text_printf(b,"%d (%.*s) %c",(int)visible_pid,
				TASK_COMM_LEN-1,name,state);
			for(unsigned field=4;!r&&field<=52;field++)
				r=text_printf(b," %lld",(long long)fields[field]);
			if(!r)r=text_puts(b,"\n");
			break;
		case PROC_PID_STATUS:
			{
			char mems_hex[((NUMA_MAX_NODES+31)/32)*9+1]={0};
			char mems_list[512]={0};
			char cpus_hex[CPUMASK_WORDS*9]={0};
			char cpus_list[CPUMASK_MAX_CPUS*4]={0};
			cpumask_t cpus;
			uint64_t sig_pending=0,sig_shared=0,sig_blocked=0;
			uint64_t sig_ignored=0,sig_caught=0;
			uint64_t sig_qlimit=info.sigpending_limit;
			unsigned sig_qsize=0;
			task_mm_stats mmstats;
			uint64_t untag_mask=UINT64_MAX;
#if defined(__aarch64__)
			untag_mask=UINT64_C(0x00ffffffffffffff);
#endif
			task_mm_stats_get(t,&mmstats);
			if(t->signals){
				signal_handlers*handlers;
				uintn_t flags=spinlock_lock_irqsave(&t->signals->lock);
				sig_pending=t->signals->pending;
				sig_blocked=t->signals->blocked;
				spinlock_unlock_irqrestore(&t->signals->lock,flags);
				sig_shared=t->group?signal_group_pending_mask(t->group,~0ULL,0):0;
				handlers=signal_state_handlers_get(t->signals);
				if(handlers){
					spinlock_lock(&handlers->lock);
					for(unsigned sig=1;sig<=NSIG;sig++){
						uint64_t bit=sigmask(sig);
						if(handlers->action[sig-1].handler==SIG_IGN)
							sig_ignored|=bit;
						else if(handlers->action[sig-1].handler!=SIG_DFL)
							sig_caught|=bit;
					}
					spinlock_unlock(&handlers->lock);
					signal_state_handlers_put(handlers);
				}
				sig_qsize=(unsigned)__builtin_popcountll(sig_pending|sig_shared);
			}
			r=task_mems_text(n->pid,mems_hex,sizeof(mems_hex),
				mems_list,sizeof(mems_list));
			if(r)break;
			if((r=cgroup_task_cpus_allowed(t,&cpus))!=0)break;
			if(!cpumask_format_hex(&cpus,cpus_hex,sizeof(cpus_hex))||
				!cpumask_format_list(&cpus,cpus_list,sizeof(cpus_list))){
				r=EINVAL;
				break;
			}
			r=text_puts(b,"Name:\t");
			if(!r)r=append_task_name(b,comm,true);
			if(!r)r=text_printf(
				b,"\nUmask:\t%#04o\nState:\t%c (%s)\nTgid:\t%d\nNgid:\t0\n"
				"Pid:\t%d\nPPid:\t%d\nTracerPid:\t0\n"
				"Uid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n"
				"FDSize:\t%llu\nGroups:\t",(unsigned)info.umask,state,
				task_linux_state_text(info.state),(int)visible_tgid,
				(int)visible_pid,(int)visible_ppid,(unsigned)info.uid,
				(unsigned)info.euid,(unsigned)info.suid,(unsigned)info.fsuid,
				(unsigned)info.gid,(unsigned)info.egid,(unsigned)info.sgid,
				(unsigned)info.fsgid,(unsigned long long)info.fd_limit
			);
			for(uint32_t i=0;!r&&i<info.ngroups;i++)
				r=text_printf(b,"%s%u",i?" ":"",(unsigned)info.groups[i]);
			if(!r)r=text_puts(b," \n");
			if(!r)r=append_ns_chain(b,"NStgid",t,mount_ns,false);
			if(!r)r=append_ns_chain(b,"NSpid",t,mount_ns,true);
			if(!r){
				if(info.pgid>0)group=task_find_get(info.pgid);
				r=group?append_ns_chain(b,"NSpgid",group,mount_ns,false):
					text_printf(b,"NSpgid:\t0\n");
			}
			if(!r){
				if(info.sid>0)session=task_find_get(info.sid);
				r=session?append_ns_chain(b,"NSsid",session,mount_ns,false):
					text_printf(b,"NSsid:\t0\n");
			}
			if(!r)r=text_printf(b,"Kthread:\t%u\n",
				(info.flags&TASK_FLAG_KTHREAD)?1U:0U);
			if(!r&&t->mm)r=text_printf(b,
				"VmPeak:\t%8llu kB\nVmSize:\t%8llu kB\n"
				"VmLck:\t%8llu kB\nVmPin:\t%8llu kB\nVmHWM:\t%8llu kB\n"
				"VmRSS:\t%8llu kB\nRssAnon:\t%8llu kB\n"
				"RssFile:\t%8llu kB\nRssShmem:\t%8llu kB\nVmData:\t%8llu kB\n"
				"VmStk:\t%8llu kB\nVmExe:\t%8llu kB\nVmLib:\t%8llu kB\n"
				"VmPTE:\t%8llu kB\nVmSwap:\t%8llu kB\n",
				(unsigned long long)(mmstats.hiwater_vm_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vsize_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vm_lck_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vm_pin_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.hiwater_rss_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.rss_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.rss_anon*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.rss_file*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.rss_shmem*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vm_data_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vm_stk_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vm_exe_pages*PAGE_SIZE/1024U),
				(unsigned long long)(mmstats.vm_lib_pages*PAGE_SIZE/1024U),
				(unsigned long long)0,
				(unsigned long long)(mmstats.swap_pages*PAGE_SIZE/1024U));
			if(!r&&t->mm)r=text_printf(b,
				"CoreDumping:\t0\nTHP_enabled:\t0\nuntag_mask:\t%#lx\n",
				(unsigned long)untag_mask);
			if(!r)r=text_printf(b,
				"Threads:\t%u\nSigQ:\t%u/%llu\n"
				"SigPnd:\t%016llx\nShdPnd:\t%016llx\n"
				"SigBlk:\t%016llx\nSigIgn:\t%016llx\n"
				"SigCgt:\t%016llx\n",
				(unsigned)task_thread_count(info.pid),sig_qsize,
				(unsigned long long)sig_qlimit,
				(unsigned long long)sig_pending,(unsigned long long)sig_shared,
				(unsigned long long)sig_blocked,(unsigned long long)sig_ignored,
				(unsigned long long)sig_caught);
			if (!r)
				r = text_printf(
				    b,
				    "CapInh:\t%016llx\nCapPrm:\t%016llx\n"
				    "CapEff:\t%016llx\nCapBnd:\t%016llx\n"
				    "CapAmb:\t%016llx\n",
				    (unsigned long long)info.cap_inheritable,
				    (unsigned long long)info.cap_permitted,
				    (unsigned long long)info.cap_effective,
				    (unsigned long long)info.cap_bounding,
				    (unsigned long long)info.cap_ambient);
			if (!r)
				r = text_printf(b, "NoNewPrivs:\t%d\n",
						info.no_new_privs ? 1 : 0);
			if (!r)
				r = text_printf(b, "Seccomp:\t%u\nSeccomp_filters:\t%u\n",
					info.seccomp_filters ? 2 : 0, info.seccomp_filters);
			if(!r)r=text_puts(b,"Speculation_Store_Bypass:\tunknown\n"
				"SpeculationIndirectBranch:\tunsupported\n");
			if(!r)r=text_printf(b,"Cpus_allowed:\t%s\nCpus_allowed_list:\t%s\n",
				cpus_hex,cpus_list);
			if(!r)r=text_printf(
				b,"Mems_allowed:\t%s\nMems_allowed_list:\t%s\n",
				mems_hex,mems_list);
			if (!r)
				r = text_printf(b, "AuxRole:\t%s%s%s\n",
					info.aux_role == 1 ? "service" :
					info.aux_role == 2 ? "admin" :
					info.aux_role == 3 ? "manager" :
					info.aux_role == 4 ? "accessibility" : "none",
					info.aux_role_unit[0] ? " " : "", info.aux_role_unit);
			if (!r)
				r = text_printf(b, "AuxCtxSwitches:\t%"FMT_U64"\n",
					(unsigned long long)info.switches);
			if(!r)r=text_printf(b,
				"voluntary_ctxt_switches:\t%llu\n"
				"nonvoluntary_ctxt_switches:\t%llu\n",
				(unsigned long long)info.voluntary_switches,
				(unsigned long long)info.involuntary_switches);
			}
			break;
		case PROC_PID_MAPS:r=build_task_maps(b,n,t);break;
		case PROC_PID_ENVIRON:r=build_task_environment(b,n,t);break;
		case PROC_PID_CGROUP:{
			// cgroup2 alone, as hierarchy 0
			char path[FILE_PATH_MAX];
			r=cgroup_task_path(t,path,sizeof(path));
			if(!r)r=text_printf(b,"0::%s\n",path);
		}break;
		case PROC_PID_TIMENS_OFFSETS:{
			time_namespace*ns;
			time_offset monotonic,boottime;
			ns=time_ns_for_children(t);
			if(!ns){
				r=ESRCH;
				break;
			}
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
		case PROC_PID_MOUNTS:r=build_task_mounts(b,false,t);break;
		case PROC_PID_MOUNTINFO:r=build_task_mounts(b,true,t);break;
		default:r=EISDIR;break;
	}
	if(group)task_put(group);
	if(session)task_put(session);
	task_put(t);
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
