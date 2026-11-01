/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/reboot.h>
#include <kernel/task/task-api.h>

static int build_interrupts(text_buffer *b)
{
	unsigned int cursor = 0;
	uint64_t ticks;
	irq_stat st;

	CHKRET(text_printf(b, "TICK:"));
	for (size_t i = 0; sched_cpu_ticks(i, &ticks); i++)
		CHKRET(text_printf(b, " %llu", (unsigned long long)ticks));
	CHKRET(text_printf(b, "  scheduler ticks per CPU\n"));
	while (irq_stat_next(&cursor, &st))
		CHKRET(text_printf(b, "%4u: %10llu %-8s hw%-5llu %s\n", st.irq,
				   (unsigned long long)st.count,
				   st.enabled ? "enabled" : "disabled",
				   (unsigned long long)st.hwirq, st.name ?: "(unnamed)"));
	return 0;
}

static int build_text(text_buffer*b,const proc_node*n){
	uint64_t ms;
	const char*cmdline;
	if(unlikely(!b||!n))RET(EINVAL);
	switch(n->kind){
		case PROC_CMDLINE:
			cmdline=cmdline_get()?:"";
			CHKRET(text_append(b,cmdline,strlen(cmdline)));
			return text_append(b,"\n",1);
		case PROC_CPUINFO:return build_cpuinfo(b);
		case PROC_FILESYSTEMS:return build_filesystems(b);
		case PROC_INTERRUPTS:return build_interrupts(b);
		case PROC_MEMINFO:return build_meminfo(b);
		case PROC_UPTIME:
			ms=timer_read_milliseconds();
			return text_printf(b,"%llu.%02llu 0.00\n",(unsigned long long)(ms/1000),(unsigned long long)((ms%1000)/10));
		case PROC_VERSION:
			return text_printf(b,"AuxiliaryOS version %s (%s) #1 %s\n",CONFIG_VERSION,CONFIG_BUILD_FQDN,CONFIG_BUILD_DATE);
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
		case PROC_NET_DNS:return build_net_dns(b);
		case PROC_NET_IF_INET6:return build_net_if_inet6(b);
		case PROC_NET_IPV6_ROUTE:return build_net_ipv6_route(b);
		case PROC_PID_CMDLINE:case PROC_PID_COMM:
		case PROC_PID_MOUNTINFO:case PROC_PID_MOUNTS:
		case PROC_PID_STAT:case PROC_PID_STATUS:case PROC_PID_REGS:
		case PROC_PID_CGROUP:case PROC_PID_TIMENS_OFFSETS:
		case PROC_PID_MAPS:case PROC_PID_ENVIRON:
			return build_task_text(b,n);
		case PROC_PID_NUMA_MAPS:return build_task_numa_maps(b,n->pid);
		default:RET(EISDIR);
	}
}

static bool refresh_text_on_rewind(proc_kind kind){
	return kind==PROC_NET_DEV||kind==PROC_NET_ROUTE||kind==PROC_NET_ARP||kind==PROC_NET_TCP||kind==PROC_NET_UDP||kind==PROC_NET_TCP6||
		kind==PROC_NET_UDP6||kind==PROC_NET_DNS||kind==PROC_NET_IF_INET6||kind==PROC_NET_IPV6_ROUTE||
		kind==PROC_PID_REGS;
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
		free(old);
	}
	free(text.data);
	return r;
}

int read_text(proc_node*n,off_t pos,void*buffer,size_t count,size_t*copied){
	size_t offset;
	int r;
	if(unlikely(!n||!buffer||!copied||pos<0))RET(EINVAL);
	*copied=0;
	CHKRET(mutex_lock(&n->text_lock));
	r=ensure_text_locked(n,pos==0&&refresh_text_on_rewind(n->kind));
	if(r==0&&(uint64_t)pos<n->text_len){
		offset=(size_t)pos;
		*copied=MIN(count,n->text_len-offset);
		memcpy(buffer,n->text+offset,*copied);
	}
	mutex_unlock(&n->text_lock);
	return r;
}

int proc_sysrq_trigger(char key){
	switch(key){
		case 'c':
			log_emerg("sysrq: trigger a crash");
			panic("sysrq triggered crash");
		case 'b':
			log_emerg("sysrq: resetting");
			return kern_reboot(REBOOT_REBOOT_WARM);
		default:
			log_info("sysrq: ignoring key '%c'",key);
			return 0;
	}
}
