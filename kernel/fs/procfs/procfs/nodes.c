#include"procfs-private.h"
#include<kernel/ns/nsfs.h>
#include<kernel/ns/time.h>
#include <kernel/ns/capable.h>
#include<kernel/ns/user.h>
#include<kernel/mm/vma.h>
#include<kernel/core/sysrq.h>
#include<kernel/security/security.h>
#include<kernel/security/read-file.h>

typedef struct proc_named_node{
	const char*name;
	proc_kind kind;
}proc_named_node;

static const struct security_module*security_module_named(const char*name){
	if(!name)return NULL;
	for(size_t index=0;index<security_module_count();index++){
		const struct security_module*module=security_module_at(index);
		if(module&&!strcmp(module->name,name))return module;
	}
	return NULL;
}

static const proc_named_node root_entries[]={
	{"bus",PROC_BUS},
	{"net",PROC_NET},
	{"cmdline",PROC_CMDLINE},
	{"cpuinfo",PROC_CPUINFO},
	{"diskstats",PROC_DISKSTATS},
	{"filesystems",PROC_FILESYSTEMS},
	{"interrupts", PROC_INTERRUPTS},
	{"meminfo",PROC_MEMINFO},
	{"mounts",PROC_MOUNTS_LINK},
	{"self",PROC_SELF_LINK},
	{"sysrq-trigger",PROC_SYSRQ_TRIGGER},
	{"uptime",PROC_UPTIME},
	{"version",PROC_VERSION},
};

static const proc_named_node net_entries[]={
	{"dev",PROC_NET_DEV},
	{"route",PROC_NET_ROUTE},
	{"arp",PROC_NET_ARP},
	{"tcp",PROC_NET_TCP},
	{"udp",PROC_NET_UDP},
	{"tcp6",PROC_NET_TCP6},
	{"udp6",PROC_NET_UDP6},
	{"if_inet6",PROC_NET_IF_INET6},
	{"ipv6_route",PROC_NET_IPV6_ROUTE},
};

static const proc_named_node pid_entries[]={
	{"attr",PROC_PID_ATTR_DIR},
	{"cgroup",PROC_PID_CGROUP},
	{"cmdline",PROC_PID_CMDLINE},
	{"comm",PROC_PID_COMM},
	{"environ",PROC_PID_ENVIRON},
	{"maps",PROC_PID_MAPS},
	{"mem",PROC_PID_MEM},
	{"mountinfo",PROC_PID_MOUNTINFO},
	{"mounts",PROC_PID_MOUNTS},
	{"ns",PROC_PID_NS},
	{"numa_maps",PROC_PID_NUMA_MAPS},
	{"stat",PROC_PID_STAT},
	{"status",PROC_PID_STATUS},
	{"timens_offsets",PROC_PID_TIMENS_OFFSETS},
};

static bool parse_decimal_pid(const char*name,pid_t*out){
	uint64_t value=0;
	if(!name||!name[0]||name[0]=='0')return false;
	for(const char*p=name;*p;p++){
		if(*p<'0'||*p>'9'||value>((uint64_t)INT_MAX-(unsigned)(*p-'0'))/10)return false;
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
	if(
		!name||strlen(name)!=4||name[2]!='.'||
		!parse_hex(name,2,&slot)||!parse_hex(name+3,1,&func)||slot>31||func>7
	)return false;
	if(devfn)*devfn=PCI_DEVFN(slot,func);
	return true;
}

pci_dev*find_pci_device(uint16_t domain,uint8_t bus,uint8_t devfn){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&dev->bus->number==bus&&dev->devfn==devfn)return dev;
	return NULL;
}

static bool pci_bus_exists(uint16_t domain,uint8_t bus){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&dev->bus->number==bus)return true;
	return false;
}

static bool task_exists(pid_namespace*ns,pid_t pid){
	task*t;
	if(!(t=task_find_ns_get(ns,(uint32_t)pid,true)))return false;
	task_put(t);
	return true;
}

static proc_node*new_node(
	proc_kind kind,pid_t pid,uint16_t domain,uint8_t bus,uint8_t devfn,
	pid_namespace*pid_ns
){
	proc_node*n=zalloc(sizeof(*n));
	if(!n)return NULL;
	n->kind=kind,n->pid=pid,n->domain=domain,n->bus=bus,n->devfn=devfn;
	if(pid_ns)n->pid_ns=container_of(ns_get(&pid_ns->ns),pid_namespace,ns);
	mutex_init(&n->text_lock,"proc-text");
	return n;
}

task*proc_task_get(const proc_node*n){
	task*t;
	if(!n||!n->pid_ns||n->pid<=0)return NULL;
	if(n->task)t=task_get(n->task);
	else t=task_find_ns_get(n->pid_ns,(uint32_t)n->pid,true);
	if(!t)return NULL;
	sched_lock_acquire();
	bool dead=t->state==TASK_DEAD;
	sched_lock_release();
	if(dead){task_put(t);return NULL;}
	return t;
}

struct mm_struct*proc_mm_ref_current(const proc_node*n){
	task*t;
	mm_struct*mm=NULL;
	if(!n||!n->mm||(t=proc_task_get(n))==NULL)return NULL;
	sched_lock_acquire();
	if(t->mm==n->mm&&!t->mm_releasing)mm=mm_ref(t->mm);
	sched_lock_release();
	task_put(t);
	return mm;
}

static void proc_mm_release(proc_node*n){
	if(!n||!n->mm)return;
	if(n->mm_object_hold)mm_object_put(n->mm);
	else mm_unref(n->mm);
	n->mm=NULL,n->mm_object_hold=false;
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
		r=task_pid_ns_snapshot(n->pid_ns,NULL,0,&written,&initial);
		if(unlikely(r!=0))break;
		if(unlikely(initial>SIZE_MAX/sizeof(*pids))){
			r=EOVERFLOW;
			break;
		}
		if(initial){
			pids=malloc(initial*sizeof(*pids));
			if(unlikely(!pids)){
				r=ENOMEM;
				break;
			}
		}
		r=task_pid_ns_snapshot(n->pid_ns,pids,initial,&written,&total);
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

file_type kind_type(proc_kind kind){
	switch(kind){
		case PROC_ROOT:case PROC_NET:case PROC_BUS:case PROC_PCI_ROOT:case PROC_PCI_BUS:
		case PROC_PID_DIR:case PROC_PID_NS:case PROC_PID_ATTR_DIR:
		case PROC_PID_ATTR_MODULE:return FILE_FOLDER;
		case PROC_MOUNTS_LINK:case PROC_SELF_LINK:case PROC_PID_NS_LINK:return FILE_SYMLINK;
		default:return FILE_NORMAL;
	}
}

static mode_t kind_mode(proc_kind kind){
	if(kind_type(kind)==FILE_FOLDER)return 0555;
	if(kind_type(kind)==FILE_SYMLINK)return 0777;
	if(kind==PROC_PCI_CONFIG)return 0644;
	if(kind==PROC_PID_TIMENS_OFFSETS)return 0644;
	if(kind==PROC_SYSRQ_TRIGGER)return 0200;
	if(kind==PROC_PID_MEM)return 0600;
	if(kind==PROC_PID_ENVIRON)return 0400;
	if(kind==PROC_PID_COMM)return 0644;
	if(kind==PROC_PID_ATTR_VALUE)return 0666;
	return 0444;
}

static file*make_child(file*parent,const char*name,proc_node*n){
	file*fo;
	task*owner;
	if(unlikely(!parent||!name||!n))return NULL;
	if(unlikely(!(fo=file_new_child(parent,name,kind_type(n->kind)))))return NULL;
	if(!n->owner_valid&&n->pid>0&&
		(n->kind==PROC_PID_DIR||n->kind>=PROC_PID_CMDLINE)&&
		(owner=proc_task_get(n))!=NULL){
		mm_struct*owner_mm=task_mm_ref(owner);
		task_info_snapshot info;
		bool have=task_info_get_task(owner,&info)==0;
		bool root=(have&&info.scope==TASK_KERN)||
			(n->kind!=PROC_PID_DIR&&owner_mm&&
			__atomic_load_n(&owner_mm->nondumpable,__ATOMIC_ACQUIRE));
		if(owner_mm)mm_unref(owner_mm);
		n->owner_uid=root||!have?0:info.euid;
		n->owner_gid=root||!have?0:info.egid;
		n->owner_valid=true;
		task_put(owner);
	}
	fo->userdata=n;
	fo->mode=kind_mode(n->kind);
	if(n->kind==PROC_PID_ATTR_VALUE&&n->lsm_attr==LSM_ATTR_PREV)
		fo->mode=0444;
	if(n->owner_valid){
		fo->owner_uid=n->owner_uid;
		fo->owner_gid=n->owner_gid;
		fo->owner_valid=true;
	}
	fo->ino=((uint64_t)n->kind+1)<<56;
	if(n->kind==PROC_PCI_BUS||n->kind==PROC_PCI_CONFIG)
		fo->ino|=(uint64_t)n->domain<<32|(uint64_t)n->bus<<8|n->devfn;
	else fo->ino|=(uint32_t)n->pid;
	if(n->kind==PROC_PID_TIMENS_OFFSETS){
		task*current=task_current();
		if(current){
			struct user_namespace*user=current_user_ns();
			task_info_snapshot info;
			n->timens_opener_user_ns=user?&user->ns:NULL;
			if(task_info_get_task(current,&info)==0)
				n->timens_caps=info.cap_effective;
		}
	}
	return fo;
}

static int bind_proc_task(proc_node*n){
	task*t;
	if(n->task)return 0;
	if(!(t=proc_task_get(n)))return ESRCH;
	n->task=t;
	task_ptrace_mode mode=n->kind==PROC_PID_MEM?
		TASK_PTRACE_ATTACH_FSCREDS:TASK_PTRACE_FSCREDS;
	int r=task_ptrace_mm_environ_get(t,mode,&n->mm,&n->environment);
	if(r){
		task_info_snapshot info;
		if(r==ESRCH&&(
			task_info_get_task(t,&info)!=0||
			info.state==TASK_ZOMBIE||info.state==TASK_DEAD||
			(info.scope==TASK_KERN&&
			(n->kind==PROC_PID_MAPS||n->kind==PROC_PID_NUMA_MAPS))))return 0;
		return r;
	}
	if(!mm_object_get(n->mm)){
		mm_unref(n->mm);
		n->mm=NULL;
		return ESRCH;
	}
	mm_unref(n->mm);
	n->mm_object_hold=true;
	return 0;
}

static int open_named(
	file*parent,file**out,const char*name,const proc_named_node*entries,
	size_t count,pid_t pid,pid_namespace*pid_ns,file_flag flag
){
	for(size_t i=0;i<count;i++)if(strcmp(name,entries[i].name)==0){
		proc_node*n=new_node(entries[i].kind,pid,0,0,0,pid_ns);
		file*fo;
		int r;
		if(unlikely(!n))RET(ENOMEM);
		if(!(flag&FILE_PATH)&&
			(entries[i].kind==PROC_PID_MAPS||entries[i].kind==PROC_PID_NUMA_MAPS||
			entries[i].kind==PROC_PID_ENVIRON||entries[i].kind==PROC_PID_MEM)){
			r=bind_proc_task(n);
			if(r!=0){
				proc_mm_release(n);
				if(n->environment)task_environment_put(n->environment);
				if(n->task)task_put(n->task);
				if(n->pid_ns)ns_put(&n->pid_ns->ns);
				free(n);
				return r;
			}
			r=proc_check_dumpable(n);
			if(r!=0){
				proc_mm_release(n);
				if(n->environment)task_environment_put(n->environment);
				if(n->task)task_put(n->task);
				if(n->pid_ns)ns_put(&n->pid_ns->ns);
				free(n);
				return r;
			}
		}
		if(unlikely(!(fo=make_child(parent,name,n)))){
			proc_mm_release(n);
			if(n->environment)task_environment_put(n->environment);
			if(n->task)task_put(n->task);
			if(n->pid_ns)ns_put(&n->pid_ns->ns);
			free(n);
			RET(ENOMEM);
		}
		*out=fo;
		return 0;
	}
	RET(ENOENT);
}

static int proc_mount(filesystem*fs,file*root){
	pid_namespace*pid_ns=fs?fs->userdata:NULL;
	proc_node*n;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(!pid_ns){
		task*current=task_current();
		pid_ns=current?pid_ns_active_get(current):NULL;
		if(!pid_ns){
			pid_ns=pid_ns_initial();
			if(pid_ns)ns_get(&pid_ns->ns);
		}
		fs->userdata=pid_ns;
	}
	if(unlikely(!(n=new_node(PROC_ROOT,0,0,0,0,pid_ns))))RET(ENOMEM);
	root->userdata=n;
	root->type=FILE_FOLDER;
	root->mode=0555;
	root->ino=1;
	return 0;
}

static int proc_umount(filesystem*fs){
	pid_namespace*pid_ns=fs?fs->userdata:NULL;
	if(fs)fs->userdata=NULL;
	if(pid_ns)ns_put(&pid_ns->ns);
	return 0;
}

static int proc_open(file*parent,file**out,const char*name,file_flag flag){
	proc_node*p,*n=NULL;
	file*fo;
	pid_t pid;
	uint16_t domain;
	uint8_t bus,devfn;
	int r;
	if(unlikely(!parent||!out||!name||(p=parent->userdata)==NULL))RET(EINVAL);
	*out=NULL;
	switch(p->kind){
		case PROC_ROOT:
			r=open_named(parent,out,name,root_entries,ARRAYLEN(root_entries),0,p->pid_ns,flag);
			if(r!=ENOENT)return r;
			if(!parse_decimal_pid(name,&pid)||!task_exists(p->pid_ns,pid))RET(ENOENT);
			n=new_node(PROC_PID_DIR,pid,0,0,0,p->pid_ns);
			break;
		case PROC_BUS:
			if(strcmp(name,"pci")!=0)RET(ENOENT);
			n=new_node(PROC_PCI_ROOT,0,0,0,0,p->pid_ns);
			break;
		case PROC_NET:
			return open_named(parent,out,name,net_entries,ARRAYLEN(net_entries),0,p->pid_ns,flag);
		case PROC_PCI_ROOT:
			if(strcmp(name,"devices")==0){
				n=new_node(PROC_PCI_DEVICES,0,0,0,0,p->pid_ns);
				break;
			}
			if(!parse_bus(name,&domain,&bus)||!pci_bus_exists(domain,bus))RET(ENOENT);
			{
				char canonical[8];
				if(format_bus_name(canonical,sizeof(canonical),domain,bus)!=0||strcmp(name,canonical)!=0)RET(ENOENT);
			}
			n=new_node(PROC_PCI_BUS,0,domain,bus,0,p->pid_ns);
			break;
		case PROC_PCI_BUS:
			if(!parse_function(name,&devfn)||!find_pci_device(p->domain,p->bus,devfn))RET(ENOENT);
			n=new_node(PROC_PCI_CONFIG,0,p->domain,p->bus,devfn,p->pid_ns);
			break;
		case PROC_PID_DIR:
			if(!task_exists(p->pid_ns,p->pid))RET(ENOENT);
			return open_named(parent,out,name,pid_entries,ARRAYLEN(pid_entries),
				p->pid,p->pid_ns,flag);
		case PROC_PID_NS:{
			bool children=false;
			const char*lookup=name;
			namespace_type*type;
			if(!task_exists(p->pid_ns,p->pid))RET(ENOENT);
			if(!strcmp(name,"pid_for_children"))children=true,lookup="pid";
			if(!strcmp(name,"time_for_children"))children=true,lookup="time";
			if(!(type=ns_type_by_name(lookup))||!type->initial)RET(ENOENT);
			n=new_node(PROC_PID_NS_LINK,p->pid,0,0,0,p->pid_ns);
			if(n)n->ns_type=type->index,n->ns_for_children=children;
			break;
		}
		case PROC_PID_ATTR_DIR:case PROC_PID_ATTR_MODULE:{
			if(!task_exists(p->pid_ns,p->pid))RET(ENOENT);
			unsigned attr=security_attr_id(name);
			const struct security_module*module=NULL;
			if(!attr&&p->kind==PROC_PID_ATTR_DIR)module=security_module_named(name);
			if(!attr&&!module)RET(ENOENT);
			n=new_node(attr?PROC_PID_ATTR_VALUE:PROC_PID_ATTR_MODULE,
				p->pid,0,0,0,p->pid_ns);
			if(n){
				n->lsm_attr=attr;
				n->lsm_id=module?module->ops->id:p->lsm_id;
				n->task=proc_task_get(p);
				if(attr){
					if(!n->task){
						r=ESRCH;
						if(n->pid_ns)ns_put(&n->pid_ns->ns);
						free(n);
						return r;
					}else{
						mm_struct*held=NULL;
						if(!task_ptrace_mm_get(n->task,TASK_PTRACE_FSCREDS,&held)&&held){
							if(mm_object_get(held)){
								n->mm=held;
								n->mm_object_hold=true;
								mm_unref(held);
							}else mm_unref(held);
						}
					}
				}
			}
			break;
		}
		default:RET(ENOTDIR);
	}
	if(unlikely(!n))RET(ENOMEM);
	if(unlikely(!(fo=make_child(parent,name,n)))){
		proc_mm_release(n);
		if(n->task)task_put(n->task);
		if(n->pid_ns)ns_put(&n->pid_ns->ns);
		if(n->timens_opener_user_ns)ns_put(n->timens_opener_user_ns);
		free(n);
		RET(ENOMEM);
	}
	*out=fo;
	return 0;
}

static int proc_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	if(fo->userdata){
		proc_node*n=fo->userdata;
		free(n->text);
		free(n->pids);
		proc_mm_release(n);
		if(n->environment)task_environment_put(n->environment);
		if(n->task)task_put(n->task);
		if(n->pid_ns)ns_put(&n->pid_ns->ns);
		if(n->timens_opener_user_ns)ns_put(n->timens_opener_user_ns);
		free(n);
	}
	fo->userdata=NULL;
	return 0;
}

int proc_readlink(file*fo,char*target,size_t len,size_t*used){
	proc_node*n;
	int nbytes;
	char dynamic[32];
	const char*value=NULL;
	size_t available,copy;
	if(unlikely(!fo||!target||!used||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PROC_MOUNTS_LINK)value="self/mounts";
	else if(n->kind==PROC_PID_NS_LINK){
		task*tsk=proc_task_get(n);
		nsproxy*proxy;
		ns_common*ns;
		const namespace_type*type;
		if(!tsk)RET(ENOENT);
		if(!task_ptrace_may_access(tsk,TASK_PTRACE_FSCREDS)){
			task_put(tsk);
			RET(EACCES);
		}
		proxy=task_nsproxy_get(tsk);
		task_put(tsk);
		if(!proxy)RET(ENOENT);
		ns=n->ns_for_children?nsproxy_for_children(proxy,n->ns_type):ns_get(proxy->ns[n->ns_type]);
		type=ns?ns->type:ns_type_by_index(n->ns_type);
		if(!ns||!type){
			nsproxy_put(proxy);
			RET(ENOENT);
		}
		nbytes=snprintf(dynamic,sizeof(dynamic),"%s:[%u]",
			type->name,(unsigned)ns->inum);
		ns_put(ns);
		nsproxy_put(proxy);
		if(unlikely(nbytes<0||(size_t)nbytes>=sizeof(dynamic)))RET(EOVERFLOW);
		value=dynamic;
	}
	else if(n->kind==PROC_SELF_LINK){
		task*t=task_current();
		pid_t pid;
		if(unlikely(!t))RET(ENOENT);
		if(unlikely((pid=(pid_t)task_tgid_nr(t,n->pid_ns))<=0))RET(ENOENT);
		nbytes=snprintf(dynamic,sizeof(dynamic),"%d",(int)pid);
		if(unlikely(nbytes<0||(size_t)nbytes>=sizeof(dynamic)))RET(EOVERFLOW);
		value=dynamic;
	}else RET(EINVAL);
	available=strlen(value),copy=MIN(available,len);
	memcpy(target,value,copy);
	*used=copy;
	return 0;
}

static int proc_read(file*fo,void*buffer,size_t count,size_t*done,off_t*pos){
	proc_node*n;
	pci_dev*dev;
	size_t copy=0;
	off_t off=file_io_offset(fo,pos);
	int r=0;
	if(unlikely(!fo||!buffer||!done||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(off<0))RET(EINVAL);
	CHKRET(proc_check_dumpable(n));
	if(n->kind==PROC_PCI_CONFIG){
		if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		r=pci_user_config_read(dev,(size_t)off,buffer,count,&copy);
	}else if(n->kind==PROC_PID_MEM)r=read_task_memory(n,off,buffer,count,&copy);
	else if(n->kind==PROC_PID_ATTR_VALUE){
		void*value=NULL;size_t size=0;uint64_t flags=0;
		task*target=proc_task_get(n);
		if(!target)r=ESRCH;
		else{
			size=count;
			r=security_attr_get(target,n->lsm_id,n->lsm_attr,&value,&size,&flags);
			if(r==E2BIG){
				size_t full=size;
				r=security_attr_get(target,n->lsm_id,n->lsm_attr,&value,&full,&flags);
				if(!r)size=full;
			}
			task_put(target);
			if(!r){
				if((uint64_t)off<size){
					copy=MIN(size-(size_t)off,count);
					memcpy(buffer,(uint8_t*)value+off,copy);
				}
				free(value);
			}
		}
	}
	else if(kind_type(n->kind)==FILE_FOLDER)r=EISDIR;
	else if(kind_type(n->kind)==FILE_SYMLINK)r=EINVAL;
	else r=read_text(n,off,buffer,count,&copy);
	if(r==0)file_io_advance(fo,pos,copy);
	*done=copy;
	return r;
}

static const char*skip_time_space(const char*p){
	while(*p==' '||*p=='\t')p++;
	return p;
}

static int parse_time_offset_line(
	const char**pp,time_offset*out
){
	const char*p=skip_time_space(*pp),*name;
	char*end;
	clockid_t clock;
	size_t len;
	if(!*p||*p=='\n')ERET(EINVAL);
	for(name=p;*p&&*p!=' '&&*p!='\t'&&*p!='\n';p++);
	len=(size_t)(p-name);
	if(len==1&&*name=='1')clock=CLOCK_MONOTONIC;
	else if(len==1&&*name=='7')clock=CLOCK_BOOTTIME;
	else if(len==9&&!memcmp(name,"monotonic",9))clock=CLOCK_MONOTONIC;
	else if(len==8&&!memcmp(name,"boottime",8))clock=CLOCK_BOOTTIME;
	else ERET(EINVAL);
	if(*p!=' '&&*p!='\t')ERET(EINVAL);
	p=skip_time_space(p);
	errno=0;
	out->sec=strtoll(p,&end,10);
	if(end==p||errno==ERANGE||(*end!=' '&&*end!='\t'))ERET(EINVAL);
	p=skip_time_space(end);
	errno=0;
	out->nsec=strtoll(p,&end,10);
	if(end==p||errno==ERANGE)ERET(EINVAL);
	p=skip_time_space(end);
	if(*p=='\n')p++;
	else if(*p)ERET(EINVAL);
	*pp=p;
	return clock;
}

static int write_timens_offsets(proc_node*n,const void*buffer,size_t count,size_t*done){
	time_offset monotonic,boottime,*m=NULL,*b=NULL;
	time_offset value;
	time_namespace*ns;
	task*cur=task_current(),*target;
	char*text;
	const char*p;
	int parsed,offsets=0;
	if(!n||!buffer||!done||count>=PAGE_SIZE)RET(EINVAL);
	if (!cur || !task_capable(cur, NS_CAP_SYS_TIME))
		RET(EPERM);
	if(!(text=malloc(count+1)))RET(ENOMEM);
	memcpy(text,buffer,count),text[count]=0;
	p=text;
	while(*skip_time_space(p)&&offsets<2){
		if((parsed=parse_time_offset_line(&p,&value))<0){
			parsed=-parsed;
			goto out;
		}
		switch(parsed){
			case CLOCK_MONOTONIC:monotonic=value,m=&monotonic;break;
			case CLOCK_BOOTTIME:boottime=value,b=&boottime;break;
			default:parsed=EINVAL;goto out;
		}
		offsets++;
	}
	if(!offsets){
		parsed=EINVAL;
		goto out;
	}
	if(!(target=proc_task_get(n))){
		parsed=ESRCH;
		goto out;
	}
	ns=time_ns_for_children(target);
	task_put(target);
	if(!ns){
		parsed=ESRCH;
		goto out;
	}
	bool capable=false;
	for(ns_common*user=ns->ns.owner;user;user=user->parent)
		if(user==n->timens_opener_user_ns){
			capable=(n->timens_caps&(UINT64_C(1)<<NS_CAP_SYS_TIME))!=0;
			break;
		}
	if(!capable){
		ns_put(&ns->ns);
		parsed=EPERM;
		goto out;
	}
	parsed=time_ns_set_offsets(ns,m,b);
	ns_put(&ns->ns);
	if(!parsed)*done=count;
out:
	free(text);
	return parsed;
}

static int write_task_comm(proc_node*n,const void*buffer,size_t count,
	size_t*done,off_t*pos){
	task*target,*current=task_current();
	size_t length=MIN(count,(size_t)TASK_COMM_LEN-1U);
	int r;
	(void)pos;
	if(!current||(target=proc_task_get(n))==NULL)RET(ESRCH);
	if(!task_same_thread_group(current,target)){
		task_put(target);
		RET(EINVAL);
	}
	r=task_set_comm(target,buffer,length);
	task_put(target);
	if(!r)*done=count;
	return r;
}

static int proc_write(
	file*fo,const void*buffer,size_t count,size_t*done,off_t*pos
){
	proc_node*n;
	pci_dev*dev;
	size_t wrote=0;
	off_t off=file_io_offset(fo,pos);
	int r;
	if(unlikely(!fo||!buffer||!done||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(off<0))RET(EINVAL);
	CHKRET(proc_check_dumpable(n));
	if(n->kind==PROC_SYSRQ_TRIGGER){
		return kern_sysrq_proc_write(buffer,count,done);
	}
	if(n->kind==PROC_PID_TIMENS_OFFSETS){
		if(off)RET(EINVAL);
		return write_timens_offsets(n,buffer,count,done);
	}
	if(n->kind==PROC_PID_ATTR_VALUE){
		task*current=task_current();
		bool same_mm=false;
		if(current){
			sched_lock_acquire();
			same_mm=current->mm==n->mm;
			sched_lock_release();
		}
		if(!current||!n->mm||!same_mm)RET(EPERM);
		task*target=proc_task_get(n);
		if(!target)RET(ESRCH);
		if(current!=target){
			task_put(target);RET(EACCES);
		}
		if(count>PAGE_SIZE)count=PAGE_SIZE;
		if(off){task_put(target);RET(EINVAL);}
		r=security_attr_set(target,n->lsm_id,n->lsm_attr,buffer,count,0);
		task_put(target);
		if(!r){*done=count;file_io_advance(fo,pos,count);}
		return r;
	}
	if(n->kind==PROC_PID_COMM){
		r=write_task_comm(n,buffer,count,done,pos);
		if(!r)file_io_advance(fo,pos,*done);
		return r;
	}
	if(n->kind==PROC_PID_MEM){
		r=write_task_memory(n,off,buffer,count,&wrote);
		if(r==0)file_io_advance(fo,pos,wrote);
		*done=wrote;
		return r;
	}
	if(unlikely(n->kind!=PROC_PCI_CONFIG))
		RET(kind_type(n->kind)==FILE_FOLDER?EISDIR:EPERM);
	if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
	if((r=security_locked_down(LOCKDOWN_PCI_ACCESS)))return r;
	r=pci_user_config_write(dev,(size_t)off,buffer,count,&wrote);
	if(r==0)file_io_advance(fo,pos,wrote);
	*done=wrote;
	return r;
}

/*
 * Shell redirection opens with O_TRUNC. As on Linux, a writable proc file
 * has no length to cut, so the request is accepted and ignored.
 */
static int proc_truncate(file*fo,uint64_t size){
	proc_node*n;
	(void)size;
	if(unlikely(!fo||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PROC_SYSRQ_TRIGGER||n->kind==PROC_PCI_CONFIG||
		n->kind==PROC_PID_MEM||n->kind==PROC_PID_COMM||
		n->kind==PROC_PID_TIMENS_OFFSETS||n->kind==PROC_PID_ATTR_VALUE)return 0;
	RET(kind_type(n->kind)==FILE_FOLDER?EISDIR:EPERM);
}

static int proc_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	proc_node*n;
	(void)value;
	(void)mm;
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
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&dev->bus->number==bus)return true;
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
	int used;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))){
		if(
			!dev->bus||!dev->bus->domain||
			dev->bus->domain->number!=n->domain||dev->bus->number!=n->bus
		)continue;
		if(at++!=index)continue;
		used=snprintf(name,len,"%02x.%x",PCI_SLOT(dev->devfn),PCI_FUNC(dev->devfn));
		if(unlikely(used<0||(size_t)used>=len))RET(ENAMETOOLONG);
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

static int ns_readdir(size_t index,char*name,size_t len){
	size_t at=0;
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		namespace_type*type=ns_type_by_index(i);
		if(!type||!type->initial)continue;
		if(at++!=index)continue;
		if(unlikely(strlcpy(name,type->name,len)>=len))RET(ENAMETOOLONG);
		return 0;
	}
	RET(ENOENT);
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
			if(!task_exists(n->pid_ns,n->pid))RET(ENOENT);
			return named_readdir(pid_entries,ARRAYLEN(pid_entries),index,name,len);
		case PROC_PID_NS:return ns_readdir(index,name,len);
		case PROC_PID_ATTR_DIR:case PROC_PID_ATTR_MODULE:
			if(index<6){
				const char*attr=security_attr_name(LSM_ATTR_CURRENT+index);
				return strlcpy(name,attr,len)>=len?ENAMETOOLONG:0;
			}
			if(n->kind==PROC_PID_ATTR_MODULE)RET(ENOENT);
			{
				const struct security_module*module=security_module_at(index-6);
				if(!module)RET(ENOENT);
				return strlcpy(name,module->name,len)>=len?ENAMETOOLONG:0;
			}
		default:RET(ENOTDIR);
	}
}

static int proc_readdir_info(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	proc_node*parent=fo->userdata;
	proc_kind kind;
	pid_t pid=0;
	uint16_t domain=0;
	uint8_t bus=0,devfn=0;
	int r=proc_readdir(fo,index,name,len);
	if(r)return r;
	switch(parent->kind){
		case PROC_ROOT:
			if(index<ARRAYLEN(root_entries))kind=root_entries[index].kind;
			else{
				kind=PROC_PID_DIR;
				if(!parse_decimal_pid(name,&pid))return EIO;
			}
			break;
		case PROC_BUS:kind=PROC_PCI_ROOT;break;
		case PROC_NET:kind=net_entries[index].kind;break;
		case PROC_PCI_ROOT:
			if(!strcmp(name,"devices"))kind=PROC_PCI_DEVICES;
			else{
				kind=PROC_PCI_BUS;
				if(!parse_bus(name,&domain,&bus))return EIO;
			}
			break;
		case PROC_PCI_BUS:
			kind=PROC_PCI_CONFIG;domain=parent->domain;bus=parent->bus;
			if(!parse_function(name,&devfn))return EIO;
			break;
		case PROC_PID_DIR:kind=pid_entries[index].kind;pid=parent->pid;break;
		case PROC_PID_NS:kind=PROC_PID_NS_LINK;pid=parent->pid;break;
		case PROC_PID_ATTR_DIR:
			kind=index<6?PROC_PID_ATTR_VALUE:PROC_PID_ATTR_MODULE;
			pid=parent->pid;break;
		case PROC_PID_ATTR_MODULE:
			kind=PROC_PID_ATTR_VALUE;pid=parent->pid;break;
		default:return EIO;
	}
	info->ino=((uint64_t)kind+1)<<56;
	if(kind==PROC_PCI_BUS||kind==PROC_PCI_CONFIG)
		info->ino|=(uint64_t)domain<<32|(uint64_t)bus<<8|devfn;
	else info->ino|=(uint32_t)pid;
	info->type=file_type_to_dtype(kind_type(kind));
	return 0;
}

static int proc_open_link(struct file*link,struct file**out){
	proc_node*n;
	task*tsk;
	nsproxy*proxy;
	ns_common*ns;
	int r;
	if(!link||!out||(n=link->userdata)==NULL||n->kind!=PROC_PID_NS_LINK)return 0;
	if(!(tsk=proc_task_get(n)))RET(ENOENT);
	if(!task_ptrace_may_access(tsk,TASK_PTRACE_FSCREDS)){
		task_put(tsk);
		RET(EACCES);
	}
	proxy=task_nsproxy_get(tsk);
	task_put(tsk);
	if(!proxy)RET(ENOENT);
	ns=n->ns_for_children?nsproxy_for_children(proxy,n->ns_type):ns_get(proxy->ns[n->ns_type]);
	if(!ns){
		nsproxy_put(proxy);
		RET(ENOENT);
	}
	r=nsfs_file_open(ns,out);
	ns_put(ns);
	nsproxy_put(proxy);
	return r?r:1;
}

fs_driver proc_driver={
	.name="proc",
	.sign=PROC_SUPER_MAGIC,
	.fs_mount=proc_mount,
	.fs_umount=proc_umount,
	.fs_statfs=proc_statfs,
	.fs_open=proc_open,
	.fs_open_link=proc_open_link,
	.fs_readlink=proc_readlink,
	.fs_close=proc_close,
	.fs_read=proc_read,
	.fs_write=proc_write,
	.fs_truncate=proc_truncate,
	.fs_ioctl=proc_ioctl,
	.fs_readdir=proc_readdir_info,
	.fs_check_pos=proc_check_pos,
	.fs_get_size=proc_get_size,
};
REGISTER_FILESYSTEM_DRIVER(proc_driver);
