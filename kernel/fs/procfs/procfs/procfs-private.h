/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_PROCFS_PROCFS_PRIVATE_H
#define KERNEL_FS_PROCFS_PROCFS_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdarg.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<ctype.h>
#include<sys/stat.h>
#include<netinet/in.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/time/timer.h>
#include<kernel/pci/pci.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/tcp.h>
#include<kernel/net/udp.h>
#include<kernel/soc/cpu.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/task/task-api.h>
#include<kernel/ns/capable.h>
#include<kernel/task/environment.h>
#include<kernel/core/system-state.h>
#include<config.h>
#include<kernel/security/attrs.h>

#define PROC_SUPER_MAGIC        0x9fa0
#define LINUX_PCIIOC_CONTROLLER ('P'<<24|'C'<<16|'I'<<8)
#define LINUX_PCI_BAR_IO        0x01
#define LINUX_PCI_BAR_MEM64     0x04
#define LINUX_PCI_BAR_PREFETCH  0x08

#define LINUX_IFA_F_DADFAILED  0x08U
#define LINUX_IFA_F_DEPRECATED 0x20U
#define LINUX_IFA_F_TENTATIVE  0x40U
#define LINUX_IFA_F_PERMANENT  0x80U

#define LINUX_RT_SCOPE_HOST 0x10U
#define LINUX_RT_SCOPE_LINK 0x20U
#define LINUX_RT_SCOPE_SITE 0x40U

typedef enum proc_kind{
	PROC_ROOT,
	PROC_NET,
	PROC_NET_DEV,
	PROC_NET_ROUTE,
	PROC_NET_ARP,
	PROC_NET_TCP,
	PROC_NET_UDP,
	PROC_NET_TCP6,
	PROC_NET_UDP6,
	PROC_NET_IF_INET6,
	PROC_NET_IPV6_ROUTE,
	PROC_BUS,
	PROC_PCI_ROOT,
	PROC_PCI_DEVICES,
	PROC_PCI_BUS,
	PROC_PCI_CONFIG,
	PROC_CMDLINE,
	PROC_CPUINFO,
	PROC_DISKSTATS,
	PROC_FILESYSTEMS,
	PROC_INTERRUPTS,
	PROC_MEMINFO,
	PROC_MOUNTS_LINK,
	PROC_SELF_LINK,
	PROC_UPTIME,
	PROC_VERSION,
	PROC_SYSRQ_TRIGGER,
	PROC_PID_DIR,
	PROC_PID_CMDLINE,
	PROC_PID_COMM,
	PROC_PID_MOUNTINFO,
	PROC_PID_MOUNTS,
	PROC_PID_STAT,
	PROC_PID_STATUS,
	PROC_PID_MAPS,
	PROC_PID_MEM,
	PROC_PID_ENVIRON,
	PROC_PID_CGROUP,
	PROC_PID_TIMENS_OFFSETS,
	PROC_PID_NS,
	PROC_PID_NS_LINK,
	PROC_PID_NUMA_MAPS,
	PROC_PID_ATTR_DIR,
	PROC_PID_ATTR_VALUE,
}proc_kind;

typedef struct proc_node{
	proc_kind kind;
	pid_t pid;
	/* PID view fixed when this procfs instance was mounted. */
	pid_namespace*pid_ns;
	uint16_t domain;
	uint8_t bus;
	uint8_t devfn;
	mutex text_lock;
	char*text;
	size_t text_len;
	bool text_built;
	pid_t*pids;
	size_t pid_count;
	bool pids_built;
	struct task*task;
	struct mm_struct*mm;
	bool mm_object_hold;
	task_environment*environment;
	/* Namespace magic link: registry index and for_children alias. */
	uint8_t ns_type;
	bool ns_for_children;
	uid_t owner_uid;
	gid_t owner_gid;
	bool owner_valid;
	unsigned lsm_attr;
	ns_common*timens_opener_user_ns;
	uint64_t timens_caps;
}proc_node;

typedef struct text_buffer{
	char*data;
	size_t len;
	size_t capacity;
}text_buffer;

extern int text_reserve(text_buffer*b,size_t extra);
extern int text_append(text_buffer*b,const void*data,size_t len);
extern int text_puts(text_buffer*b,const char*text);
extern int text_printf(text_buffer*b,const char*fmt,...);
extern int build_mounts(text_buffer*b,bool mountinfo);
extern int build_task_mounts(text_buffer*b,bool mountinfo,struct task*t);
extern int build_filesystems(text_buffer*b);
extern int build_meminfo(text_buffer*b);
extern int build_diskstats(text_buffer*b);
extern int build_cpuinfo(text_buffer*b);
extern int build_uptime(text_buffer*b);
extern int build_version(text_buffer*b);
extern int build_interrupts(text_buffer*b);
extern int build_task_text(text_buffer*b,const proc_node*n);
extern struct task*proc_task_get(const proc_node*n);
extern struct mm_struct*proc_mm_ref_current(const proc_node*n);
extern int proc_mm_get_current(const proc_node*n,task_ptrace_mode mode,
	struct mm_struct**out);
extern int build_task_numa_maps(text_buffer*b,const proc_node*n);
extern int read_task_memory(const proc_node*n,off_t pos,void*buffer,size_t count,size_t*copied);
extern int write_task_memory(const proc_node*n,off_t pos,const void*buffer,size_t count,size_t*copied);
extern int proc_check_dumpable(const proc_node*n);
extern int build_pci_devices(text_buffer*b);
extern int format_ipv4(char*buffer,size_t size,uint32_t address);
extern int format_ipv6(char*buffer,size_t size,const struct in6_addr*address);
extern int build_net_dev(text_buffer*b);
extern int build_net_route(text_buffer*b);
extern int build_net_if_inet6(text_buffer*b);
extern int build_net_ipv6_route(text_buffer*b);
extern int build_net_arp(text_buffer*b);
extern int build_net_tcp_family(text_buffer*b,sa_family_t family);
extern int build_net_udp_family(text_buffer*b,sa_family_t family);
extern int ensure_text_locked(proc_node*n,bool refresh);
extern int read_text(proc_node*n,off_t pos,void*buffer,size_t count,size_t*copied);
extern pci_dev*find_pci_device(uint16_t domain,uint8_t bus,uint8_t devfn);
extern file_type kind_type(proc_kind kind);
extern int proc_readlink(file*fo,char*target,size_t len,size_t*used);
extern int proc_check_pos(file*fo,off_t pos);
extern int proc_get_size(file*fo,size_t*size);
extern int proc_statfs(filesystem*fs,struct statfs*st);
extern fs_driver proc_driver;

#endif
