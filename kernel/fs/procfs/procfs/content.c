/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include<kernel/mm/vma.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/task/task-api.h>
#include <kernel/storage/block-registry.h>
#include <kernel/ns/time.h>

static const char*interrupt_type_text(irq_type type)
{
	switch(type){
		case IRQ_TYPE_EDGE_RISING:case IRQ_TYPE_EDGE_FALLING:
		case IRQ_TYPE_EDGE_BOTH:return "Edge";
		case IRQ_TYPE_LEVEL_HIGH:case IRQ_TYPE_LEVEL_LOW:return "Level";
		default:return "None";
	}
}

int build_interrupts(text_buffer *b)
{
	system_interrupt *rows = NULL;
	system_cpu *cpus = NULL;
	system_snapshot_info info;
	system_snapshot_info cpu_info;
	int result=0;
	CHKRET(system_interrupts_get(&rows, &info));
	if(system_cpu_topology_get(&cpus,&cpu_info)!=0||!cpu_info.count){
		free(cpus);
		cpus=NULL;
		cpu_info.count=1;
	}
	cpu_info.count=MIN(cpu_info.count,(size_t)IRQ_STAT_CPU_COUNT);
	if((result=text_puts(b, "            "))!=0)goto out;
	for(size_t cpu=0;cpu<cpu_info.count;cpu++)
		if((result=text_printf(b,"CPU%-8zu%s",cpu,cpu+1==cpu_info.count?"\n":""))!=0)goto out;
	for (size_t i = 0; i < info.count; i++) {
		if((result=text_printf(b, "%4u:", rows[i].irq))!=0)goto out;
		for(size_t cpu=0;cpu<cpu_info.count;cpu++)
			if((result=text_printf(b," %10llu",
				(unsigned long long)rows[i].cpu_count[cpu]))!=0)goto out;
		if((result=text_printf(b, "  %-8s %4llu %-8s-%-8s\n",rows[i].controller,
			(unsigned long long)rows[i].hwirq,
			interrupt_type_text(rows[i].type),rows[i].name))!=0)goto out;
	}
	out:
	free(cpus);
	free(rows);
	return result;
}

int build_uptime(text_buffer*b){
	system_uptime uptime;
	system_uptime_get(&uptime);
	uint64_t uptime_ns=time_ns_add_boottime(uptime.uptime_ns);
	uint64_t idle=uptime.have_idle_cpu?uptime.idle_cpu_ns:0;
	return text_printf(b,"%llu.%02llu %llu.%02llu\n",
		(unsigned long long)(uptime_ns/1000000000ULL),
		(unsigned long long)((uptime_ns%1000000000ULL)/10000000ULL),
		(unsigned long long)(idle/1000000000ULL),
		(unsigned long long)((idle%1000000000ULL)/10000000ULL));
}

int build_version(text_buffer*b){
	kernel_identity identity;
	system_identity_get(&identity);
	return text_printf(b,"Linux version %s (%s) (%s) #1 %s\n",
		identity.release,identity.build_id,identity.compiler,identity.version);
}

static int build_text(text_buffer*b,const proc_node*n){
	const char*cmdline;
	if(unlikely(!b||!n))RET(EINVAL);
	switch(n->kind){
		case PROC_CMDLINE:
			cmdline=cmdline_get()?:"";
			CHKRET(text_append(b,cmdline,strlen(cmdline)));
			return text_append(b,"\n",1);
		case PROC_CPUINFO:return build_cpuinfo(b);
		case PROC_DISKSTATS:return build_diskstats(b);
		case PROC_FILESYSTEMS:return build_filesystems(b);
		case PROC_INTERRUPTS:return build_interrupts(b);
		case PROC_MEMINFO:return build_meminfo(b);
		case PROC_UPTIME:
			return build_uptime(b);
		case PROC_VERSION:return build_version(b);
		/* Write-only, as on Linux; reading it yields nothing. */
		case PROC_SYSRQ_TRIGGER:return 0;
		case PROC_PCI_DEVICES:return build_pci_devices(b);
		case PROC_NET_DEV:return build_net_dev(b);
		case PROC_NET_ROUTE:return build_net_route(b);
		case PROC_NET_ARP:return build_net_arp(b);
		case PROC_NET_TCP:return build_net_tcp_family(b,AF_INET);
		case PROC_NET_UDP:return build_net_udp_family(b,AF_INET);
		case PROC_NET_TCP6:return build_net_tcp_family(b,AF_INET6);
		case PROC_NET_UDP6:return build_net_udp_family(b,AF_INET6);
		case PROC_NET_IF_INET6:return build_net_if_inet6(b);
		case PROC_NET_IPV6_ROUTE:return build_net_ipv6_route(b);
		case PROC_PID_CMDLINE:case PROC_PID_COMM:
		case PROC_PID_MOUNTINFO:case PROC_PID_MOUNTS:
		case PROC_PID_STAT:case PROC_PID_STATUS:
		case PROC_PID_CGROUP:case PROC_PID_TIMENS_OFFSETS:
		case PROC_PID_MAPS:case PROC_PID_ENVIRON:
			return build_task_text(b,n);
		case PROC_PID_NUMA_MAPS:return build_task_numa_maps(b,n);
		default:RET(EISDIR);
	}
}

static bool refresh_text_on_rewind(proc_kind kind){
	return kind==PROC_NET_DEV||kind==PROC_NET_ROUTE||kind==PROC_NET_ARP||kind==PROC_NET_TCP||kind==PROC_NET_UDP||kind==PROC_NET_TCP6||
		kind==PROC_NET_UDP6||kind==PROC_NET_IF_INET6||kind==PROC_NET_IPV6_ROUTE||
		kind==PROC_DISKSTATS||kind==PROC_UPTIME||kind==PROC_PID_MAPS||
		kind==PROC_PID_ENVIRON||kind==PROC_PID_NUMA_MAPS||
		kind==PROC_PID_STAT||kind==PROC_PID_STATUS;
}

static int captured_mm_live(proc_node*n){
	mm_struct*mm;
	int r=proc_mm_get_current(n,TASK_PTRACE_FSCREDS,&mm);
	if(r)return r;
	mm_unref(mm);
	return 0;
}

int ensure_text_locked(proc_node*n,bool refresh){
	text_buffer text={0};
	char*old;
	int r;
	if(unlikely(!n))RET(EINVAL);
	if(n->text_built&&!refresh)return 0;
	r=build_text(&text,n);
	if(r==0){
		old=n->text;
		n->text=text.data,n->text_len=text.len,n->text_built=true;
		text.data=NULL;
		kvfree(old);
	}
	kvfree(text.data);
	return r;
}

int read_text(proc_node*n,off_t pos,void*buffer,size_t count,size_t*copied){
	size_t offset;
	int r;
	if(unlikely(!n||!buffer||!copied||pos<0))RET(EINVAL);
	*copied=0;
	CHKRET(mutex_lock(&n->text_lock));
	if(n->kind==PROC_PID_MAPS||n->kind==PROC_PID_ENVIRON||
		n->kind==PROC_PID_NUMA_MAPS){
		int mm_result=captured_mm_live(n);
		if(mm_result==ESRCH||mm_result==ESTALE){
			kvfree(n->text);
			n->text=NULL,n->text_len=0,n->text_built=true;
			mutex_unlock(&n->text_lock);
			return 0;
		}
		if(mm_result){
			mutex_unlock(&n->text_lock);
			return mm_result;
		}
	}
	r=ensure_text_locked(n,pos==0&&refresh_text_on_rewind(n->kind));
	if(r==0&&(uint64_t)pos<n->text_len){
		offset=(size_t)pos;
		*copied=MIN(count,n->text_len-offset);
		memcpy(buffer,n->text+offset,*copied);
	}
	mutex_unlock(&n->text_lock);
	return r;
}
