/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Process and system information virtual filesystem.
 */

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
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/filesystem.h>
#include<kernel/cmdline.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/page.h>
#include<kernel/timer.h>
#include<kernel/pci.h>
#include<kernel/netdevice.h>
#include<kernel/ipv4.h>
#include<kernel/driver/cpu.h>
#include<config.h>

#define PROC_SUPER_MAGIC        0x9fa0
#define LINUX_PCIIOC_CONTROLLER ('P'<<24|'C'<<16|'I'<<8)
#define LINUX_PCI_BAR_IO        0x01
#define LINUX_PCI_BAR_MEM64     0x04
#define LINUX_PCI_BAR_PREFETCH  0x08

typedef enum proc_kind{
	PROC_ROOT,
	PROC_NET,
	PROC_NET_DEV,
	PROC_NET_ROUTE,
	PROC_NET_ARP,
	PROC_BUS,
	PROC_PCI_ROOT,
	PROC_PCI_DEVICES,
	PROC_PCI_BUS,
	PROC_PCI_CONFIG,
	PROC_CMDLINE,
	PROC_CPUINFO,
	PROC_FILESYSTEMS,
	PROC_MEMINFO,
	PROC_MOUNTS_LINK,
	PROC_SELF_LINK,
	PROC_UPTIME,
	PROC_VERSION,
	PROC_PID_DIR,
	PROC_PID_CMDLINE,
	PROC_PID_COMM,
	PROC_PID_MOUNTINFO,
	PROC_PID_MOUNTS,
	PROC_PID_STAT,
	PROC_PID_STATUS,
}proc_kind;

typedef struct proc_node{
	proc_kind kind;
	pid_t pid;
	uint16_t domain;
	uint8_t bus,devfn;
	mutex text_lock;
	char*text;
	size_t text_len;
	bool text_built;
	pid_t*pids;
	size_t pid_count;
	bool pids_built;
}proc_node;

typedef struct text_buffer{
	char*data;
	size_t len,capacity;
}text_buffer;

typedef struct proc_named_node{
	const char*name;
	proc_kind kind;
}proc_named_node;

static const proc_named_node root_entries[]={
	{"bus",PROC_BUS},
	{"net",PROC_NET},
	{"cmdline",PROC_CMDLINE},
	{"cpuinfo",PROC_CPUINFO},
	{"filesystems",PROC_FILESYSTEMS},
	{"meminfo",PROC_MEMINFO},
	{"mounts",PROC_MOUNTS_LINK},
	{"self",PROC_SELF_LINK},
	{"uptime",PROC_UPTIME},
	{"version",PROC_VERSION},
};
static const proc_named_node net_entries[]={
	{"dev",PROC_NET_DEV},
	{"route",PROC_NET_ROUTE},
	{"arp",PROC_NET_ARP},
};
static const proc_named_node pid_entries[]={
	{"cmdline",PROC_PID_CMDLINE},
	{"comm",PROC_PID_COMM},
	{"mountinfo",PROC_PID_MOUNTINFO},
	{"mounts",PROC_PID_MOUNTS},
	{"stat",PROC_PID_STAT},
	{"status",PROC_PID_STATUS},
};

static int text_reserve(text_buffer*b,size_t extra){
	size_t want,capacity;
	char*data;
	if(unlikely(!b||extra>SIZE_MAX-b->len-1))RET(EOVERFLOW);
	want=b->len+extra+1;
	if(want<=b->capacity)return 0;
	capacity=b->capacity?:512;
	while(capacity<want){
		if(unlikely(capacity>SIZE_MAX/2)){capacity=want;break;}
		capacity*=2;
	}
	if(unlikely(!(data=realloc(b->data,capacity))))RET(ENOMEM);
	b->data=data,b->capacity=capacity;
	return 0;
}

static int text_append(text_buffer*b,const void*data,size_t len){
	if(unlikely(!b||(!data&&len)))RET(EINVAL);
	CHKRET(text_reserve(b,len));
	if(len)memcpy(b->data+b->len,data,len);
	b->len+=len,b->data[b->len]=0;
	return 0;
}

static int text_puts(text_buffer*b,const char*text){
	return text_append(b,text,strlen(text));
}

static int text_printf(text_buffer*b,const char*fmt,...){
	va_list va;
	char*line=NULL;
	ssize_t len;
	int r;
	va_start(va,fmt);
	len=vasprintf(&line,fmt,va);
	va_end(va);
	if(unlikely(len<0||!line))RET(ENOMEM);
	r=text_append(b,line,(size_t)len);
	free(line);
	return r;
}

static int append_escaped(text_buffer*b,const char*value){
	const char*p=value?:"";
	for(;*p;p++)switch(*p){
		case ' ':CHKRET(text_puts(b,"\\040"));break;
		case '\t':CHKRET(text_puts(b,"\\011"));break;
		case '\n':CHKRET(text_puts(b,"\\012"));break;
		case '\\':CHKRET(text_puts(b,"\\134"));break;
		default:CHKRET(text_append(b,p,1));break;
	}
	return 0;
}

static int append_mount_options(text_buffer*b,uint64_t flags,const char*extra){
	CHKRET(text_puts(b,(flags&MS_RDONLY)?"ro":"rw"));
	if(flags&MS_NOSUID)CHKRET(text_puts(b,",nosuid"));
	if(flags&MS_NODEV)CHKRET(text_puts(b,",nodev"));
	if(flags&MS_NOEXEC)CHKRET(text_puts(b,",noexec"));
	if(flags&MS_SYNCHRONOUS)CHKRET(text_puts(b,",sync"));
	if(flags&MS_DIRSYNC)CHKRET(text_puts(b,",dirsync"));
	if(flags&MS_NOATIME)CHKRET(text_puts(b,",noatime"));
	if(flags&MS_NODIRATIME)CHKRET(text_puts(b,",nodiratime"));
	if(flags&MS_RELATIME)CHKRET(text_puts(b,",relatime"));
	if(flags&MS_STRICTATIME)CHKRET(text_puts(b,",strictatime"));
	if(extra&&extra[0]){
		CHKRET(text_append(b,",",1));
		CHKRET(append_escaped(b,extra));
	}
	return 0;
}

static int mount_records_get(
	filesystem_mount_record**out,size_t*count
){
	filesystem_mount_record*records=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(filesystem_mount_snapshot(NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial&&unlikely(!(records=zalloc(initial*sizeof(*records)))))RET(ENOMEM);
		r=filesystem_mount_snapshot(records,initial,&written,&total);
		if(unlikely(r!=0)){free(records);RET(r);}
		if(total<=initial){*out=records,*count=written;return 0;}
		free(records),records=NULL;
	}
	RET(EAGAIN);
}

static int build_mounts(text_buffer*b,bool mountinfo){
	filesystem_mount_record*records=NULL;
	size_t count=0;
	int r=mount_records_get(&records,&count);
	if(unlikely(r!=0))return r;
	for(size_t i=0;i<count;i++){
		filesystem_mount_record*m=&records[i];
		if(mountinfo){
			if(unlikely((r=text_printf(b,"%llu %llu %u:%u / ",
			   (unsigned long long)m->mount_id,
			   (unsigned long long)m->parent_id,major(m->dev),minor(m->dev)))!=0))break;
			if(unlikely((r=append_escaped(b,m->target))!=0||
			   (r=text_append(b," ",1))!=0||
			   (r=append_mount_options(b,m->flags,NULL))!=0||
			   (r=text_puts(b," - "))!=0||
			   (r=append_escaped(b,m->type))!=0||
			   (r=text_append(b," ",1))!=0||
			   (r=append_escaped(b,m->source))!=0||
			   (r=text_append(b," ",1))!=0||
			   (r=append_mount_options(b,m->flags,m->options))!=0||
			   (r=text_append(b,"\n",1))!=0))break;
		}else{
			if(unlikely((r=append_escaped(b,m->source))!=0||
			   (r=text_append(b," ",1))!=0||
			   (r=append_escaped(b,m->target))!=0||
			   (r=text_append(b," ",1))!=0||
			   (r=append_escaped(b,m->type))!=0||
			   (r=text_append(b," ",1))!=0||
			   (r=append_mount_options(b,m->flags,m->options))!=0||
			   (r=text_puts(b," 0 0\n"))!=0))break;
		}
	}
	free(records);
	return r;
}

static int driver_records_get(fs_driver***out,size_t*count){
	fs_driver**drivers=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(fs_driver_snapshot(NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*drivers)))RET(EOVERFLOW);
		if(initial&&unlikely(!(drivers=malloc(initial*sizeof(*drivers)))))RET(ENOMEM);
		r=fs_driver_snapshot(drivers,initial,&written,&total);
		if(unlikely(r!=0)){free(drivers);RET(r);}
		if(total<=initial){*out=drivers,*count=written;return 0;}
		free(drivers),drivers=NULL;
	}
	RET(EAGAIN);
}

static int build_filesystems(text_buffer*b){
	fs_driver**drivers=NULL;
	size_t count=0;
	int r=driver_records_get(&drivers,&count);
	if(unlikely(r!=0))return r;
	for(size_t i=0;i<count;i++){
		if(!drivers[i]->requires_device)
			if(unlikely((r=text_puts(b,"nodev\t"))!=0))break;
		if(unlikely((r=text_printf(b,"%s\n",drivers[i]->name))!=0))break;
	}
	free(drivers);
	return r;
}

static int build_meminfo(text_buffer*b){
	uint64_t total=(uint64_t)mm_page_total_count()*PAGE_SIZE/1024;
	uint64_t free=(uint64_t)mm_page_free_count()*PAGE_SIZE/1024;
	uint64_t heap=(uint64_t)mm_get_heap_usage()/1024;
	return text_printf(b,
		"MemTotal:       %8llu kB\n"
		"MemFree:        %8llu kB\n"
		"MemAvailable:   %8llu kB\n"
		"Buffers:        %8u kB\n"
		"Cached:         %8u kB\n"
		"KernelHeap:     %8llu kB\n",
		(unsigned long long)total,(unsigned long long)free,
		(unsigned long long)free,0U,0U,(unsigned long long)heap
	);
}

static int build_cpuinfo(text_buffer*b){
	size_t found=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		if(!cpus_virt_map[i])continue;
		#if defined(__aarch64__)
		CHKRET(text_printf(b,
			"processor\t: %zu\nmodel name\t: ARMv8 Processor rev 0\n"
			"BogoMIPS\t: 100.00\nFeatures\t: fp asimd\n\n",found++));
		#elif defined(__arm__)
		CHKRET(text_printf(b,
			"processor\t: %zu\nmodel name\t: ARMv7 Processor rev 0\n"
			"BogoMIPS\t: 100.00\nFeatures\t: swp half thumb fastmult vfp\n\n",
			found++));
		#else
		CHKRET(text_printf(b,"processor\t: %zu\n\n",found++));
		#endif
	}
	return 0;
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

static int build_task_text(text_buffer*b,const proc_node*n){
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
			r=text_printf(b,
				"%d (%s) %c %d %d %d 0 -1 0 0 0 0 0 0 0 0 0 0 "
				"%d 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 "
				"0 0 0 0 0 0 0 0 0 0 0\n",
				(int)info.pid,name,state,(int)info.ppid,(int)info.pgid,(int)info.sid,
				info.priority
			);
			break;
		case PROC_PID_STATUS:
			r=text_printf(b,
				"Name:\t%s\nState:\t%c (%s)\nTgid:\t%d\nNgid:\t0\n"
				"Pid:\t%d\nPPid:\t%d\nTracerPid:\t0\n"
				"Uid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\n"
				"FDSize:\t64\nGroups:\t0\nNStgid:\t%d\nNSpid:\t%d\n"
				"NSpgid:\t%d\nNSsid:\t%d\nThreads:\t1\n",
				name,state,task_state_to_str(info.state,"unknown"),(int)info.pid,
				(int)info.pid,(int)info.ppid,(int)info.pid,(int)info.pid,
				(int)info.pgid,(int)info.sid
			);
			break;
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
	CHKRET(text_printf(b,"%02x%02x\t%04x%04x\t%x",dev->bus->number,
		dev->devfn,dev->vendor,dev->device,dev->irq<0?0:dev->irq));
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++)CHKRET(text_printf(
		b,"\t%16llx",(unsigned long long)proc_pci_resource_start(&dev->resource[i])
	));
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++)CHKRET(text_printf(
		b,"\t%16llx",(unsigned long long)dev->resource[i].size
	));
	CHKRET(text_printf(b,"\t%s\n",
		dev->driver&&dev->driver->name?dev->driver->name:""));
	return 0;
}

static int build_pci_devices(text_buffer*b){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		CHKRET(append_pci_device(b,dev));
	return 0;
}

static int append_ipv4(text_buffer*b,uint32_t address){
	uint32_t host=ntohl(address);
	return text_printf(b,"%u.%u.%u.%u",
		(unsigned)((host>>24)&0xff),(unsigned)((host>>16)&0xff),
		(unsigned)((host>>8)&0xff),(unsigned)(host&0xff));
}

static int build_net_dev(text_buffer*b){
	net_device_info*devices=NULL;
	size_t used=0,total=0;
	if(unlikely(!(devices=calloc(64,sizeof(*devices)))))RET(ENOMEM);
	if(netdev_snapshot(devices,64,&used,&total)!=0){free(devices);RET(EIO);}
	if(text_puts(b,
		"Inter-|   Receive                                                |  Transmit\n"
		" face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n")){
		free(devices);RET(ENOMEM);
	}
	for(size_t i=0;i<used;i++){
		net_device_info*d=&devices[i];
		if(text_printf(b,"%6s: %8llu %7llu %4llu %4llu %4u %5llu %10llu %9llu "
			"%8llu %7llu %4llu %4llu %4u %5llu %7llu %10llu\n",d->name,
			(unsigned long long)d->stats.rx_bytes,
			(unsigned long long)d->stats.rx_packets,
			(unsigned long long)d->stats.rx_errors,
			(unsigned long long)d->stats.rx_dropped,0U,
			(unsigned long long)0,(unsigned long long)0,(unsigned long long)0,
			(unsigned long long)d->stats.tx_bytes,
			(unsigned long long)d->stats.tx_packets,
			(unsigned long long)d->stats.tx_errors,
			(unsigned long long)d->stats.tx_dropped,0U,
			(unsigned long long)0,(unsigned long long)0,(unsigned long long)0)){
			free(devices);RET(ENOMEM);
		}
	}
	free(devices);
	return 0;
}

static int build_net_route(text_buffer*b){
	ipv4_route_info*routes=NULL;
	size_t used=0,total=0;
	if(unlikely(!(routes=calloc(IPV4_ROUTE_MAX+IPV4_ADDRESS_MAX,sizeof(*routes)))))RET(ENOMEM);
	if(text_puts(b,"Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n")){
		free(routes);RET(ENOMEM);
	}
	if(ipv4_route_snapshot(routes,IPV4_ROUTE_MAX+IPV4_ADDRESS_MAX,&used,&total)!=0){free(routes);RET(EIO);}
	for(size_t i=0;i<used;i++){
		ipv4_route_info*r=&routes[i];
		if(text_printf(b,"%s\t%08x\t%08x\t%04x\t0\t0\t%u\t%08x\t%u\t0\t0\n",
			r->name,(unsigned)r->destination,(unsigned)r->gateway,
			(unsigned)r->flags,(unsigned)r->metric,(unsigned)r->netmask,
			(unsigned)r->mtu)){free(routes);RET(ENOMEM);}
	}
	free(routes);
	return 0;
}

static int build_net_arp(text_buffer*b){
	ipv4_arp_info*entries=NULL;
	size_t used=0,total=0;
	if(unlikely(!(entries=calloc(IPV4_ARP_MAX,sizeof(*entries)))))RET(ENOMEM);
	if(text_puts(b,"IP address       HW type     Flags       HW address            Mask     Device\n")){
		free(entries);RET(ENOMEM);
	}
	if(ipv4_arp_snapshot(entries,IPV4_ARP_MAX,&used,&total)!=0){free(entries);RET(EIO);}
	for(size_t i=0;i<used;i++){
		ipv4_arp_info*e=&entries[i];
		if(append_ipv4(b,e->address)||text_printf(b," %8u 0x%04x %02x:%02x:%02x:%02x:%02x:%02x        *        %s\n",
			(unsigned)e->hardware_type,(unsigned)e->flags,e->hardware[0],e->hardware[1],
			e->hardware[2],e->hardware[3],e->hardware[4],e->hardware[5],e->name)){
			free(entries);RET(ENOMEM);
		}
	}
	free(entries);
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
		case PROC_MEMINFO:return build_meminfo(b);
		case PROC_UPTIME:
			ms=timer_read_milliseconds();
			return text_printf(b,"%llu.%02llu 0.00\n",
				(unsigned long long)(ms/1000),(unsigned long long)((ms%1000)/10));
		case PROC_VERSION:
			return text_printf(b,"AuxiliaryOS version %s (%s) #1 %s\n",
				CONFIG_VERSION,CONFIG_BUILD_FQDN,CONFIG_BUILD_DATE);
		case PROC_PCI_DEVICES:return build_pci_devices(b);
		case PROC_NET_DEV:return build_net_dev(b);
		case PROC_NET_ROUTE:return build_net_route(b);
		case PROC_NET_ARP:return build_net_arp(b);
		case PROC_PID_CMDLINE:case PROC_PID_COMM:
		case PROC_PID_MOUNTINFO:case PROC_PID_MOUNTS:
		case PROC_PID_STAT:case PROC_PID_STATUS:
			return build_task_text(b,n);
		default:RET(EISDIR);
	}
}

static int ensure_text(proc_node*n){
	text_buffer text={0};
	int r;
	if(unlikely(!n))RET(EINVAL);
	CHKRET(mutex_lock(&n->text_lock));
	if(n->text_built){mutex_unlock(&n->text_lock);return 0;}
	r=build_text(&text,n);
	if(r==0){
		n->text=text.data,n->text_len=text.len,n->text_built=true;
		text.data=NULL;
	}
	mutex_unlock(&n->text_lock);
	free(text.data);
	return r;
}

static bool parse_decimal_pid(const char*name,pid_t*out){
	uint64_t value=0;
	if(!name||!name[0]||name[0]=='0')return false;
	for(const char*p=name;*p;p++){
		if(*p<'0'||*p>'9'||value>((uint64_t)INT_MAX-(unsigned)(*p-'0'))/10)
			return false;
		value=value*10+(unsigned)(*p-'0');
	}
	if(!value)return false;
	if(out)*out=(pid_t)value;
	return true;
}

static bool parse_hex(const char*s,size_t len,unsigned*out){
	unsigned value=0;
	if(!s||!len)return false;
	for(size_t i=0;i<len;i++){
		unsigned digit;
		if(s[i]>='0'&&s[i]<='9')digit=(unsigned)(s[i]-'0');
		else if(s[i]>='a'&&s[i]<='f')digit=(unsigned)(s[i]-'a'+10);
		else if(s[i]>='A'&&s[i]<='F')digit=(unsigned)(s[i]-'A'+10);
		else return false;
		value=(value<<4)|digit;
	}
	if(out)*out=value;
	return true;
}

static bool proc_bus_has_domain(uint16_t domain){
	#ifdef __arm__
	return domain!=0;
	#else
	(void)domain;
	return true;
	#endif
}

static int format_bus_name(char*name,size_t len,uint16_t domain,uint8_t bus){
	int used;
	if(unlikely(!name||!len))RET(EINVAL);
	if(proc_bus_has_domain(domain))used=snprintf(name,len,"%04x:%02x",domain,bus);
	else used=snprintf(name,len,"%02x",bus);
	if(unlikely(used<0||(size_t)used>=len))RET(ENAMETOOLONG);
	return 0;
}

static bool parse_bus(const char*name,uint16_t*domain,uint8_t*bus){
	unsigned d=0,b;
	size_t len=name?strlen(name):0;
	if(len==2){
		if(!parse_hex(name,2,&b))return false;
	}else if(len==7&&name[4]==':'){
		if(!parse_hex(name,4,&d)||!parse_hex(name+5,2,&b))return false;
	}else return false;
	if(domain)*domain=(uint16_t)d;
	if(bus)*bus=(uint8_t)b;
	return true;
}

static bool parse_function(const char*name,uint8_t*devfn){
	unsigned slot,func;
	if(!name||strlen(name)!=4||name[2]!='.'||
	   !parse_hex(name,2,&slot)||!parse_hex(name+3,1,&func)||slot>31||func>7)
		return false;
	if(devfn)*devfn=PCI_DEVFN(slot,func);
	return true;
}

static pci_dev*find_pci_device(uint16_t domain,uint8_t bus,uint8_t devfn){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&
		   dev->bus->number==bus&&dev->devfn==devfn)return dev;
	return NULL;
}

static bool pci_bus_exists(uint16_t domain,uint8_t bus){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&
		   dev->bus->number==bus)return true;
	return false;
}

static bool task_exists(pid_t pid){
	task_info_snapshot info;
	return task_info_get(pid,&info)==0;
}

static proc_node*new_node(
	proc_kind kind,pid_t pid,uint16_t domain,uint8_t bus,uint8_t devfn
){
	proc_node*n=zalloc(sizeof(*n));
	if(!n)return NULL;
	n->kind=kind,n->pid=pid,n->domain=domain,n->bus=bus,n->devfn=devfn;
	mutex_init(&n->text_lock,"proc-text");
	return n;
}

static int ensure_pids(proc_node*n){
	pid_t*pids=NULL;
	size_t initial,written,total;
	int r=0;
	if(unlikely(!n||n->kind!=PROC_ROOT))RET(EINVAL);
	CHKRET(mutex_lock(&n->text_lock));
	if(n->pids_built)goto out;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		r=task_pid_snapshot(NULL,0,&written,&initial);
		if(unlikely(r!=0))break;
		if(unlikely(initial>SIZE_MAX/sizeof(*pids))){r=EOVERFLOW;break;}
		if(initial&&unlikely(!(pids=malloc(initial*sizeof(*pids))))){r=ENOMEM;break;}
		r=task_pid_snapshot(pids,initial,&written,&total);
		if(unlikely(r!=0))break;
		if(total<=initial){
			n->pids=pids,n->pid_count=written,n->pids_built=true;
			pids=NULL;
			break;
		}
		free(pids),pids=NULL;
		r=EAGAIN;
	}
	out:
	mutex_unlock(&n->text_lock);
	free(pids);
	return r;
}

static file_type kind_type(proc_kind kind){
	switch(kind){
		case PROC_ROOT:case PROC_NET:case PROC_BUS:case PROC_PCI_ROOT:case PROC_PCI_BUS:
		case PROC_PID_DIR:return FILE_FOLDER;
		case PROC_MOUNTS_LINK:case PROC_SELF_LINK:return FILE_SYMLINK;
		default:return FILE_NORMAL;
	}
}

static mode_t kind_mode(proc_kind kind){
	if(kind_type(kind)==FILE_FOLDER)return 0555;
	if(kind_type(kind)==FILE_SYMLINK)return 0777;
	if(kind==PROC_PCI_CONFIG)return 0644;
	return 0444;
}

static file*make_child(file*parent,const char*name,proc_node*n){
	file*fo;
	if(unlikely(!parent||!name||!n))return NULL;
	if(unlikely(!(fo=file_new_child(parent,name,kind_type(n->kind)))))return NULL;
	fo->userdata=n;
	fo->mode=kind_mode(n->kind);
	fo->ino=((uint64_t)n->kind+1)<<56;
	if(n->kind==PROC_PCI_BUS||n->kind==PROC_PCI_CONFIG)
		fo->ino|=(uint64_t)n->domain<<32|(uint64_t)n->bus<<8|n->devfn;
	else fo->ino|=(uint32_t)n->pid;
	return fo;
}

static int open_named(
	file*parent,file**out,const char*name,const proc_named_node*entries,
	size_t count,pid_t pid
){
	for(size_t i=0;i<count;i++)if(strcmp(name,entries[i].name)==0){
		proc_node*n=new_node(entries[i].kind,pid,0,0,0);
		file*fo;
		if(unlikely(!n))RET(ENOMEM);
		if(unlikely(!(fo=make_child(parent,name,n)))){free(n);RET(ENOMEM);}
		*out=fo;
		return 0;
	}
	RET(ENOENT);
}

static int proc_mount(filesystem*fs,file*root){
	proc_node*n;
	(void)fs;
	if(unlikely(!root))RET(EINVAL);
	if(unlikely(!(n=new_node(PROC_ROOT,0,0,0,0))))RET(ENOMEM);
	root->userdata=n;
	root->type=FILE_FOLDER;
	root->mode=0555;
	root->ino=1;
	return 0;
}

static int proc_open(file*parent,file**out,const char*name,file_flag flag){
	proc_node*p,*n=NULL;
	file*fo;
	pid_t pid;
	uint16_t domain;
	uint8_t bus,devfn;
	int r;
	(void)flag;
	if(unlikely(!parent||!out||!name||(p=parent->userdata)==NULL))RET(EINVAL);
	*out=NULL;
	switch(p->kind){
		case PROC_ROOT:
			r=open_named(parent,out,name,root_entries,ARRAYLEN(root_entries),0);
			if(r!=ENOENT)return r;
			if(!parse_decimal_pid(name,&pid)||!task_exists(pid))RET(ENOENT);
			n=new_node(PROC_PID_DIR,pid,0,0,0);
			break;
		case PROC_BUS:
			if(strcmp(name,"pci")!=0)RET(ENOENT);
			n=new_node(PROC_PCI_ROOT,0,0,0,0);
			break;
		case PROC_NET:
			return open_named(parent,out,name,net_entries,ARRAYLEN(net_entries),0);
		case PROC_PCI_ROOT:
			if(strcmp(name,"devices")==0){
				n=new_node(PROC_PCI_DEVICES,0,0,0,0);
				break;
			}
			if(!parse_bus(name,&domain,&bus)||!pci_bus_exists(domain,bus))RET(ENOENT);
			{
				char canonical[8];
				if(format_bus_name(canonical,sizeof(canonical),domain,bus)!=0||
				   strcmp(name,canonical)!=0)RET(ENOENT);
			}
			n=new_node(PROC_PCI_BUS,0,domain,bus,0);
			break;
		case PROC_PCI_BUS:
			if(!parse_function(name,&devfn)||
			   !find_pci_device(p->domain,p->bus,devfn))RET(ENOENT);
			n=new_node(PROC_PCI_CONFIG,0,p->domain,p->bus,devfn);
			break;
		case PROC_PID_DIR:
			if(!task_exists(p->pid))RET(ENOENT);
			return open_named(parent,out,name,pid_entries,ARRAYLEN(pid_entries),p->pid);
		default:RET(ENOTDIR);
	}
	if(unlikely(!n))RET(ENOMEM);
	if(unlikely(!(fo=make_child(parent,name,n)))){free(n);RET(ENOMEM);}
	*out=fo;
	return 0;
}

static int proc_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	if(fo->userdata){
		proc_node*n=fo->userdata;
		free(n->text);
		free(n->pids);
		free(n);
	}
	fo->userdata=NULL;
	return 0;
}

static int proc_readlink(file*fo,char*target,size_t len,size_t*used){
	proc_node*n;
	int nbytes;
	char dynamic[32];
	const char*value=NULL;
	size_t available,copy;
	if(unlikely(!fo||!target||!used||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PROC_MOUNTS_LINK)value="self/mounts";
	else if(n->kind==PROC_SELF_LINK){
		task*t=task_current();
		pid_t pid;
		if(unlikely(!t))RET(ENOENT);
		if(unlikely((pid=task_get_pid(t))<=0))RET(ENOENT);
		nbytes=snprintf(dynamic,sizeof(dynamic),"%d",(int)pid);
		if(unlikely(nbytes<0||(size_t)nbytes>=sizeof(dynamic)))RET(EOVERFLOW);
		value=dynamic;
	}else RET(EINVAL);
	available=strlen(value),copy=MIN(available,len);
	memcpy(target,value,copy);
	*used=copy;
	return 0;
}

static int proc_read(file*fo,void*buffer,size_t count,size_t*done){
	proc_node*n;
	pci_dev*dev;
	size_t copy=0;
	int r=0;
	if(unlikely(!fo||!buffer||!done||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(fo->pos<0))RET(EINVAL);
	if(n->kind==PROC_PCI_CONFIG){
		if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		r=pci_user_config_read(dev,(size_t)fo->pos,buffer,count,&copy);
	}else if(kind_type(n->kind)==FILE_FOLDER)r=EISDIR;
	else if(kind_type(n->kind)==FILE_SYMLINK)r=EINVAL;
	else if(unlikely((r=ensure_text(n))!=0))goto out;
	else if((size_t)fo->pos<n->text_len){
		copy=MIN(count,n->text_len-(size_t)fo->pos);
		memcpy(buffer,n->text+fo->pos,copy);
	}
	if(r==0)fo->pos+=(off_t)copy;
	out:
	*done=copy;
	return r;
}

static int proc_write(file*fo,const void*buffer,size_t count,size_t*done){
	proc_node*n;
	pci_dev*dev;
	size_t wrote=0;
	int r;
	if(unlikely(!fo||!buffer||!done||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(fo->pos<0))RET(EINVAL);
	if(unlikely(n->kind!=PROC_PCI_CONFIG))
		RET(kind_type(n->kind)==FILE_FOLDER?EISDIR:EPERM);
	if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
	r=pci_user_config_write(dev,(size_t)fo->pos,buffer,count,&wrote);
	if(r==0)fo->pos+=(off_t)wrote;
	*done=wrote;
	return r;
}

static int proc_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	proc_node*n;
	(void)value;(void)mm;
	if(unlikely(!fo||!result||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(n->kind!=PROC_PCI_CONFIG))RET(ENOTTY);
	if(unlikely(!find_pci_device(n->domain,n->bus,n->devfn)))RET(ENODEV);
	if(action!=LINUX_PCIIOC_CONTROLLER)RET(EINVAL);
	*result=(intn_t)n->domain;
	return 0;
}

static bool pci_bus_seen_before(pci_dev*stop,uint16_t domain,uint8_t bus){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))&&dev!=stop)
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&
		   dev->bus->number==bus)return true;
	return false;
}

static int pci_root_readdir(size_t index,char*name,size_t len){
	pci_dev*dev=NULL;
	size_t at=0;
	if(index==0){
		if(unlikely(strlcpy(name,"devices",len)>=len))RET(ENAMETOOLONG);
		return 0;
	}
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))){
		uint16_t domain;
		uint8_t bus;
		if(!dev->bus||!dev->bus->domain)continue;
		domain=dev->bus->domain->number,bus=dev->bus->number;
		if(pci_bus_seen_before(dev,domain,bus))continue;
		if(++at!=index)continue;
		return format_bus_name(name,len,domain,bus);
	}
	RET(ENOENT);
}

static int pci_bus_readdir(proc_node*n,size_t index,char*name,size_t len){
	pci_dev*dev=NULL;
	size_t at=0;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))){
		if(!dev->bus||!dev->bus->domain||
		   dev->bus->domain->number!=n->domain||dev->bus->number!=n->bus)
			continue;
		if(at++!=index)continue;
		if(unlikely(snprintf(name,len,"%02x.%x",PCI_SLOT(dev->devfn),
		   PCI_FUNC(dev->devfn))>=(int)len))RET(ENAMETOOLONG);
		return 0;
	}
	RET(ENOENT);
}

static int named_readdir(
	const proc_named_node*entries,size_t count,size_t index,char*name,size_t len
){
	if(index>=count)RET(ENOENT);
	if(unlikely(strlcpy(name,entries[index].name,len)>=len))RET(ENAMETOOLONG);
	return 0;
}

static int proc_readdir(file*fo,size_t index,char*name,size_t len){
	proc_node*n;
	pid_t pid;
	if(unlikely(!fo||!name||(n=fo->userdata)==NULL))RET(EINVAL);
	switch(n->kind){
		case PROC_ROOT:
			if(index<ARRAYLEN(root_entries))return named_readdir(
				root_entries,ARRAYLEN(root_entries),index,name,len
			);
			CHKRET(ensure_pids(n));
			index-=ARRAYLEN(root_entries);
			if(index>=n->pid_count)RET(ENOENT);
			pid=n->pids[index];
			if(unlikely(snprintf(name,len,"%d",(int)pid)>=(int)len))RET(ENAMETOOLONG);
			return 0;
		case PROC_BUS:
			if(index>0)RET(ENOENT);
			if(unlikely(strlcpy(name,"pci",len)>=len))RET(ENAMETOOLONG);
			return 0;
		case PROC_NET:
			return named_readdir(net_entries,ARRAYLEN(net_entries),index,name,len);
		case PROC_PCI_ROOT:return pci_root_readdir(index,name,len);
		case PROC_PCI_BUS:return pci_bus_readdir(n,index,name,len);
		case PROC_PID_DIR:
			if(!task_exists(n->pid))RET(ENOENT);
			return named_readdir(pid_entries,ARRAYLEN(pid_entries),index,name,len);
		default:RET(ENOTDIR);
	}
}

static size_t pci_config_size(const pci_dev*dev){
	return dev&&dev->cfg_size==PCI_CFG_SPACE_EXP_SIZE?
		PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE;
}

static int proc_check_pos(file*fo,off_t pos){
	proc_node*n;
	pci_dev*dev;
	if(unlikely(!fo||pos<0||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PROC_PCI_CONFIG){
		if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		if(unlikely((uint64_t)pos>pci_config_size(dev)))RET(EINVAL);
	}
	return 0;
}

static int proc_get_size(file*fo,size_t*size){
	proc_node*n;
	pci_dev*dev;
	char target[32];
	size_t used=0;
	int r;
	if(unlikely(!fo||!size||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PROC_PCI_CONFIG){
		if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		*size=pci_config_size(dev);
		return 0;
	}
	if(kind_type(n->kind)==FILE_FOLDER)RET(EISDIR);
	if(kind_type(n->kind)==FILE_SYMLINK){
		CHKRET(proc_readlink(fo,target,sizeof(target),&used));
		*size=used;
		return 0;
	}
	r=ensure_text(n);
	*size=n->text_len;
	return r;
}

static int proc_statfs(filesystem*fs,struct statfs*st){
	(void)fs;
	if(unlikely(!st))RET(EINVAL);
	st->f_type=PROC_SUPER_MAGIC;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_namelen=FILE_NAME_MAX-1;
	return 0;
}

static fs_driver proc_driver={
	.name="proc",
	.sign=PROC_SUPER_MAGIC,
	.fs_mount=proc_mount,
	.fs_statfs=proc_statfs,
	.fs_open=proc_open,
	.fs_readlink=proc_readlink,
	.fs_close=proc_close,
	.fs_read=proc_read,
	.fs_write=proc_write,
	.fs_ioctl=proc_ioctl,
	.fs_readdir=proc_readdir,
	.fs_check_pos=proc_check_pos,
	.fs_get_size=proc_get_size,
};
REGISTER_FILESYSTEM_DRIVER(proc_driver);

int procfs_init(void){
	file*proc=NULL;
	filesystem*mounted=NULL;
	int r;
	if((mounted=filesystem_lookup_mount("/proc"))){
		r=mounted->drv==&proc_driver?0:EBUSY;
		filesystem_unref(mounted);
		return r;
	}
	if(unlikely((r=file_open(NULL,&proc,"/proc",
	   FILE_READ|FILE_CREATE|FILE_DIR))!=0))return r;
	r=filesystem_mount_ex(
		proc,"proc","proc",NULL,MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL,NULL
	);
	file_unref(proc);
	return r;
}
