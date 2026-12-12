/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/auxv.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<unistd.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define MPOL_DEFAULT 0
#define MPOL_PREFERRED 1
#define MPOL_BIND 2
#define MPOL_INTERLEAVE 3
#define MPOL_LOCAL 4
#define MPOL_PREFERRED_MANY 5
#define MPOL_F_STATIC_NODES (1U<<15)
#define MPOL_F_RELATIVE_NODES (1U<<14)
#define MPOL_F_NODE (1U<<0)
#define MPOL_F_ADDR (1U<<1)
#define MPOL_F_MEMS_ALLOWED (1U<<2)
#define MPOL_MF_STRICT (1U<<0)
#define MPOL_MF_MOVE (1U<<1)
#define MPOL_MF_MOVE_ALL (1U<<2)

#define SYS_SET_MEMPOLICY SYS_set_mempolicy
#define SYS_GET_MEMPOLICY SYS_get_mempolicy
#define SYS_MBIND SYS_mbind
#define SYS_MIGRATE_PAGES SYS_migrate_pages
#define SYS_MOVE_PAGES SYS_move_pages
#define SYS_GETCPU SYS_getcpu
#define SYS_SCHED_SETAFFINITY SYS_sched_setaffinity
#define SYS_SCHED_GETAFFINITY SYS_sched_getaffinity

static intn_t set_policy(unsigned mode,const uint64_t*mask,uint64_t maxnode){
	return syscall(
		SYS_SET_MEMPOLICY,(uintn_t)mode,(uintn_t)mask,(uintn_t)maxnode,
		0,0,0
	);
}

static intn_t get_policy(
	int*value,uint64_t*mask,uint64_t maxnode,uintn_t address,unsigned flags
){
	return syscall(
		SYS_GET_MEMPOLICY,(uintn_t)value,(uintn_t)mask,(uintn_t)maxnode,
		address,flags,0
	);
}

static intn_t bind_policy(
	void*address,size_t length,unsigned mode,const uint64_t*mask,
	uint64_t maxnode,unsigned flags
){
	return syscall(
		SYS_MBIND,(uintn_t)address,(uintn_t)length,(uintn_t)mode,
		(uintn_t)mask,(uintn_t)maxnode,(uintn_t)flags
	);
}

static intn_t move_pages(
	void**pages,size_t count,const int*nodes,int*status,unsigned flags
){
	return syscall(
		SYS_MOVE_PAGES,0,(uintn_t)count,(uintn_t)pages,(uintn_t)nodes,
		(uintn_t)status,(uintn_t)flags
	);
}

static intn_t move_pages_pid(
	pid_t pid,void**pages,size_t count,const int*nodes,int*status,unsigned flags
){
	return syscall(
		SYS_MOVE_PAGES,(uintn_t)pid,(uintn_t)count,(uintn_t)pages,
		(uintn_t)nodes,(uintn_t)status,(uintn_t)flags
	);
}

static intn_t move_as_ids(uid_t ruid,uid_t euid,uid_t suid,pid_t target,unsigned flags){
	int pipefd[2];
	pid_t child;
	int status=0;
	long result=0;
	if(pipe(pipefd))return -1;
	child=fork();
	if(child==0){
		close(pipefd[0]);
		if(setresuid(ruid,euid,suid))_exit(100);
		result=move_pages_pid(target,NULL,0,NULL,NULL,flags);
		if(write(pipefd[1],&result,sizeof(result))!=sizeof(result))_exit(101);
		_exit(0);
	}
	close(pipefd[1]);
	if(child<0||read(pipefd[0],&result,sizeof(result))!=sizeof(result)||
		waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))
		result=-1;
	close(pipefd[0]);
	return (intn_t)result;
}

static intn_t move_as(uid_t uid,pid_t target,unsigned flags){
	return move_as_ids(uid,uid,uid,target,flags);
}

static pid_t nobody_child_ids(
	uid_t ruid,uid_t euid,uid_t suid,bool nondumpable,int*ready,int*go
){
	pid_t child=fork();
	if(child==0){
		close(ready[0]);
		close(go[1]);
		if(setresuid(ruid,euid,suid))_exit(1);
		if(prctl(PR_SET_DUMPABLE,nondumpable?0UL:1UL,0UL,0UL,0UL))_exit(2);
		char byte=0;
		if(write(ready[1],&byte,1)!=1)_exit(3);
		if(read(go[0],&byte,1)!=1)_exit(4);
		_exit(0);
	}
	close(ready[1]);
	close(go[0]);
	return child;
}

static pid_t nobody_child(uid_t uid,bool nondumpable,int*ready,int*go){
	return nobody_child_ids(uid,uid,uid,nondumpable,ready,go);
}

static void stop_child(pid_t child,int*go){
	char byte=1;
	if(child>0){
		write(go[1],&byte,1);
		waitpid(child,NULL,0);
	}
	close(go[1]);
}

#define CG "/sys/fs/cgroup"
#define GROUP_A CG "/ktest-numa-a"
#define GROUP_B CG "/ktest-numa-b"
#define GROUP_C CG "/ktest-numa-alloc"

static int write_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY);
	ssize_t n;
	if(fd<0)return -1;
	n=write(fd,text,strlen(text));
	close(fd);
	return n==(ssize_t)strlen(text)?0:-1;
}

static pid_t cpuset_target(const char*group,uid_t uid,int*ready,int*go){
	pid_t child=fork();
	if(child==0){
		char path[64];
		close(ready[0]);
		close(go[1]);
		snprintf(path,sizeof(path),"%s/cgroup.procs",group);
		if(write_file(path,"0"))_exit(1);
		if(setresuid(uid,uid,uid))_exit(2);
		void*p=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(p==MAP_FAILED)_exit(3);
		*(volatile unsigned char*)p=0x5a;
		if(write(ready[1],&p,sizeof(p))!=sizeof(p))_exit(4);
		char byte;
		if(read(go[0],&byte,1)!=1)_exit(5);
		_exit(0);
	}
	close(ready[1]);
	close(go[0]);
	return child;
}

static ssize_t read_text(const char*path,char*buffer,size_t size);

static bool cpuset_only(pid_t pid,unsigned node){
	char path[64],want[32],*text;
	bool found;
	if(!(text=malloc(PAGE_SIZE)))return false;
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	snprintf(want,sizeof(want),"Mems_allowed_list:\t%u\n",node);
	found=read_text(path,text,PAGE_SIZE)>=0&&strstr(text,want)!=NULL;
	free(text);
	return found;
}

static void test_move_pages_permissions(void){
	int ready[2],go[2],status=0;
	pid_t child,target;
	char byte;
	check(pipe(ready)==0&&pipe(go)==0,"synchronize a move_pages permission target");
	target=nobody_child(2000,false,ready,go);
	if(target<=0||read(ready[0],&byte,1)!=1){
		check(false,"start an unprivileged move_pages target");
		return;
	}
	check(move_as(0,target,0)==0,"root may move another process's pages");
	intn_t result=move_as(2000,target,0);
	if(result)printf("move_pages matching credentials returned %ld, expected 0\n",(long)result);
	check(result==0,"matching real credentials may query a dumpable target");
	check(move_as(2001,target,0)==-EPERM,"different credentials are denied with EPERM");
	check(move_as(2000,target,MPOL_MF_MOVE_ALL)==-EPERM,
		"MPOL_MF_MOVE_ALL requires CAP_SYS_NICE");
	check(move_as(0,target,MPOL_MF_MOVE_ALL)==0,
		"root holds the MOVE_ALL capability");
	stop_child(target,go);


	check(pipe(ready)==0&&pipe(go)==0,"synchronize a split-credential target");
	target=nobody_child_ids(2002,2001,2001,false,ready,go);
	if(target<=0||read(ready[0],&byte,1)!=1){
		check(false,"start a split-credential move_pages target");
		return;
	}
	check(move_as_ids(2000,2001,2001,target,0)==-EPERM,
		"REALCREDS compares the caller's real id, not its effective id");
	stop_child(target,go);

	check(pipe(ready)==0&&pipe(go)==0,"synchronize a nondumpable target");
	target=nobody_child(2000,true,ready,go);
	if(target<=0||read(ready[0],&byte,1)!=1){
		check(false,"start a nondumpable move_pages target");
		return;
	}
	check(move_as(2000,target,0)==-EPERM,"matching credentials cannot read a nondumpable target");
	check(move_as(0,target,0)==0,"the ptrace capability overrides nondumpable");
	stop_child(target,go);

	child=fork();
	if(child==0)_exit(move_pages_pid(-1,NULL,0,NULL,NULL,0)==0?1:0);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"move_pages rejects a missing target with ESRCH");
}

static intn_t migrate_pages(const uint64_t*old,const uint64_t*new){
	return syscall(
		SYS_MIGRATE_PAGES,0,64,(uintn_t)old,(uintn_t)new,0,0
	);
}

static intn_t migrate_pages_pid(
	pid_t pid,const uint64_t*old,const uint64_t*new,uint64_t maxnode
){
	return syscall(
		SYS_MIGRATE_PAGES,(uintn_t)pid,(uintn_t)maxnode,(uintn_t)old,
		(uintn_t)new,0,0
	);
}

static unsigned allowed_nodes(uint64_t*mask);

static void test_cpuset_targets(unsigned nodes){
	uint64_t mask[4]={0},old[4]={0},new[4]={0};
	unsigned node0=0,node1=0,seen=0;
	int ready[2],go[2],results[3],status=0;
	int at_node0,at_node1,resident=0;
	char buffer[32];
	void*page=NULL;
	pid_t target,caller;
	intn_t moved;
	if(nodes<2)return;
	allowed_nodes(mask);
	for(unsigned nid=0;nid<256;nid++)if(mask[nid/64]&(1ULL<<(nid%64))){
		if(!seen++)node0=nid;
		else{node1=nid;break;}
	}
	check(write_file(CG "/cgroup.subtree_control","+cpuset")==0,
		"the cpuset controller can be enabled");
	rmdir(GROUP_A);
	rmdir(GROUP_B);
	snprintf(buffer,sizeof(buffer),"%u",node0);
	if(mkdir(GROUP_A,0755)||write_file(GROUP_A "/cpuset.mems",buffer)){
		check(false,"two memory-node cpusets can be configured");
		goto out;
	}
	snprintf(buffer,sizeof(buffer),"%u",node1);
	if(mkdir(GROUP_B,0755)||write_file(GROUP_B "/cpuset.mems",buffer)){
		check(false,"a second memory-node cpuset can be configured");
		goto out;
	}
	if(pipe(ready)||pipe(go))goto out;
	target=cpuset_target(GROUP_A,2000,ready,go);
	if(target<=0||read(ready[0],&page,sizeof(page))!=sizeof(page)){
		check(false,"a process starts in a one-node cpuset");
		goto out;
	}
	at_node0=(int)node0;
	at_node1=(int)node1;
	check(cpuset_only(target,node0),"the target reports its one-node cpuset");
	moved=move_pages_pid(target,&page,1,&at_node0,&resident,0);
	check(moved==0,"move_pages accepts a node in the target task's cpuset");
	moved=move_pages_pid(target,&page,1,&at_node1,&resident,0);
	if(moved!=-EACCES)printf("  outside-node move_pages returned %ld\n",(long)moved);
	check(moved==-EACCES,
		"move_pages rejects a node outside the target task's cpuset");
	if(pipe(ready))goto stop;
	caller=fork();
	if(caller==0){
		int r[3]={-1,-1,-1};
		close(ready[0]);
		if(write_file(GROUP_B "/cgroup.procs","0")||
			setresuid(2000,2000,2000))_exit(1);
		r[0]=(int)move_pages_pid(target,&page,1,&at_node0,&resident,0);
		r[1]=(int)move_pages_pid(target,&page,1,&at_node1,&resident,0);
		old[node0/64]=1ULL<<(node0%64);
		new[node1/64]=1ULL<<(node1%64);
		r[2]=(int)migrate_pages_pid(target,old,new,256);
		if(write(ready[1],r,sizeof(r))!=sizeof(r))_exit(2);
		_exit(0);
	}
	close(ready[1]);
	if(caller>0&&read(ready[0],results,sizeof(results))==sizeof(results)){
		if(results[0]||results[1]!=-EACCES||results[2]!=-EPERM)
			printf("  cpuset probes %d %d %d\n",
				results[0],results[1],results[2]);
		check(results[0]==0,
			"move_pages follows the target cpuset, not the caller's");
		check(results[1]==-EACCES,
			"a node outside the target cpuset is still rejected");
		check(results[2]==-EPERM,
			"migrate_pages requires privilege for nodes outside the target cpuset");
	}else check(false,"move_pages runs from a differently confined caller");
	close(ready[0]);
	if(caller>0)waitpid(caller,&status,0);
	stop:
	stop_child(target,go);
	out:
	write_file(GROUP_A "/cpuset.mems","");
	write_file(GROUP_B "/cpuset.mems","");
	rmdir(GROUP_A);
	rmdir(GROUP_B);
}

static unsigned first_node_cpu(unsigned node){
	char path[64],text[256];
	char*end;
	snprintf(path,sizeof(path),"/sys/devices/system/node/node%u/cpulist",node);
	if(read_text(path,text,sizeof(text))<0)return UINT32_MAX;
	unsigned long cpu=strtoul(text,&end,10);
	if(end==text||cpu>UINT32_MAX)return UINT32_MAX;
	return (unsigned)cpu;
}

static int cpuset_alloc_member(const char*group,unsigned node,unsigned cpu){
	char path[64];
	uint64_t affinity[4]={0};
	void*pages[16];
	int status[16];
	unsigned char*base;
	snprintf(path,sizeof(path),"%s/cgroup.procs",group);
	if(write_file(path,"0"))return 1;
	affinity[cpu/64]=1ULL<<(cpu%64);
	if(syscall(SYS_SCHED_SETAFFINITY,0,sizeof(affinity),(uintn_t)affinity,
		0,0,0))return 2;
	base=mmap(NULL,16*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(base==MAP_FAILED)return 3;
	for(unsigned i=0;i<16;i++){
		base[i*PAGE_SIZE]=(unsigned char)i;
		pages[i]=base+i*PAGE_SIZE;
	}
	if(move_pages(pages,16,NULL,status,0))return 4;
	for(unsigned i=0;i<16;i++)if(status[i]!=(int)node)return 5;
	munmap(base,16*PAGE_SIZE);
	return 0;
}

static void test_cpuset_allocation(unsigned nodes){
	uint64_t mask[4]={0};
	unsigned node0=0,node1=0,seen=0,cpu;
	char buffer[32];
	int status=0;
	pid_t child;
	if(nodes<2)return;
	allowed_nodes(mask);
	for(unsigned nid=0;nid<256;nid++)if(mask[nid/64]&(1ULL<<(nid%64))){
		if(!seen++)node0=nid;
		else{node1=nid;break;}
	}
	cpu=first_node_cpu(node0);
	if(cpu==UINT32_MAX){
		check(false,"the first memory node has a CPU for allocation tests");
		return;
	}
	rmdir(GROUP_C);
	snprintf(buffer,sizeof(buffer),"%u",node1);
	if(mkdir(GROUP_C,0755)||write_file(GROUP_C "/cpuset.mems",buffer)){
		check(false,"a one-node memory cpuset can be configured");
		return;
	}
	child=fork();
	if(child==0)_exit(cpuset_alloc_member(GROUP_C,node1,cpu));
	if(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status))
		check(true,"default allocations stay inside the cpuset memory node");
	else{
		check(false,"default allocations stay inside the cpuset memory node");
		if(child>0&&WIFEXITED(status))
			printf("  cpuset allocation member failed at %d\n",
				WEXITSTATUS(status));
	}
	write_file(GROUP_C "/cpuset.mems","");
	rmdir(GROUP_C);
}

static int cpuset_mems_allowed_member(const char*group,unsigned node){
	uint64_t mask[4]={0};
	char path[64];
	int mode=-1;
	snprintf(path,sizeof(path),"%s/cgroup.procs",group);
	if(write_file(path,"0"))return 1;
	if(get_policy(&mode,mask,256,1,MPOL_F_MEMS_ALLOWED))return 2;
	if(mode!=MPOL_DEFAULT)return 3;
	if(!(mask[node/64]&(1ULL<<(node%64))))return 4;
	for(unsigned nid=0;nid<256;nid++)if(nid!=node&&
		(mask[nid/64]&(1ULL<<(nid%64))))return 5;
	return 0;
}

static void test_cpuset_mems_allowed(unsigned nodes){
	uint64_t mask[4]={0};
	unsigned node1=0,seen=0;
	char buffer[32];
	int status=0;
	pid_t child;
	if(nodes<2)return;
	allowed_nodes(mask);
	for(unsigned nid=0;nid<256;nid++)if(mask[nid/64]&(1ULL<<(nid%64))){
		if(seen++){node1=nid;break;}
	}
	rmdir(GROUP_C);
	snprintf(buffer,sizeof(buffer),"%u",node1);
	if(mkdir(GROUP_C,0755)||write_file(GROUP_C "/cpuset.mems",buffer)){
		check(false,"a one-node cpuset reports its allowed memory");
		return;
	}
	child=fork();
	if(child==0)_exit(cpuset_mems_allowed_member(GROUP_C,node1));
	if(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status))
		check(true,"MEMS_ALLOWED ignores addr and reports the cpuset memory");
	else{
		check(false,"MEMS_ALLOWED ignores addr and reports the cpuset memory");
		if(child>0&&WIFEXITED(status))
			printf("  MEMS_ALLOWED member failed at %d\n",
				WEXITSTATUS(status));
	}
	write_file(GROUP_C "/cpuset.mems","");
	rmdir(GROUP_C);
}

static unsigned allowed_nodes(uint64_t*mask){
	int mode=-1;
	memset(mask,0,32);
	if(get_policy(&mode,mask,256,0,MPOL_F_MEMS_ALLOWED))return 0;
	unsigned count=0;
	for(unsigned i=0;i<256;i++)count+=(mask[i/64]>>(i%64))&1U;
	return count;
}

static ssize_t read_text(const char*path,char*buffer,size_t size){
	int fd=open(path,O_RDONLY);
	ssize_t got;
	if(fd<0)return -1;
	got=read(fd,buffer,size-1);
	close(fd);
	if(got<0)return -1;
	buffer[got]=0;
	return got;
}

static bool linux_node_list(const char*text){
	unsigned previous=0;
	bool first=true;
	const char*at=text;
	if(!text)return false;
	if(*at=='\n')return at[1]==0;
	while(*at){
		unsigned begin=0,end;
		const char*digits=at;
		if(*at<'0'||*at>'9')return false;
		if(*at=='0'&&at[1]>='0'&&at[1]<='9')return false;
		while(*at>='0'&&*at<='9'){
			begin=begin*10U+(unsigned)(*at-'0');
			if(begin>=256U)return false;
			at++;
		}
		if(at==digits)return false;
		end=begin;
		if(*at=='-'){
			at++;
			digits=at;
			if(*at<'0'||*at>'9'||(*at=='0'&&at[1]>='0'&&at[1]<='9'))
				return false;
			end=0;
			while(*at>='0'&&*at<='9'){
				end=end*10U+(unsigned)(*at-'0');
				if(end>=256U)return false;
				at++;
			}
			if(at==digits||end<=begin)return false;
		}
		if(!first&&begin<=previous+1U)return false;
		first=false,previous=end;
		if(*at=='\n')return at[1]==0;
		if(*at++!=',')return false;
	}
	return false;
}

static bool linux_cpumap(const char*text,unsigned width){
	unsigned groups=0;
	unsigned top_bits=width%32U?width%32U:32U;
	unsigned top_digits=(top_bits+3U)/4U;
	const char*at=text;
	if(!text||!width||width>256U)return false;
	while(*at&&*at!='\n'){
		unsigned digits=0;
		bool first=groups==0;
		while((*at>='0'&&*at<='9')||(*at>='a'&&*at<='f')||
			(*at>='A'&&*at<='F'))digits++,at++;
		if(!digits||digits>8)return false;
		if(++groups>(width+31U)/32U)return false;
		if((first&&digits!=top_digits)||(!first&&digits!=8))return false;
		if(*at==','){
			if(!at[1]||at[1]=='\n')return false;
			at++;
			continue;
		}
		break;
	}
	return groups==(width+31U)/32U&&*at=='\n'&&at[1]==0;
}

static unsigned linux_cpu_width(const char*text){
	static const char prefix[]="processor\t: ";
	const char*at=text;
	unsigned width=0;
	while((at=strstr(at,prefix))!=NULL){
		unsigned cpu=0;
		at+=sizeof(prefix)-1U;
		if(*at<'0'||*at>'9')continue;
		while(*at>='0'&&*at<='9')cpu=cpu*10U+(unsigned)(*at++-'0');
		if(cpu<256U&&cpu+1U>width)width=cpu+1U;
	}
	return width;
}

static void test_pci_numa_node(void){
	static const char*paths[]={
		"/sys/devices/pci0000:00/0000:00:00.0/numa_node",
		"/sys/devices/pci0000:00/0000:00:01.0/numa_node",
		"/sys/devices/pci0000:00/0000:00:02.0/numa_node",
	};
	char text[32]={0},restore[32];
	int fd=-1,original;
	ssize_t got;
	for(size_t index=0;index<ARRAY_SIZE(paths);index++){
		fd=open(paths[index],O_RDWR);
		if(fd>=0)break;
	}
	if(fd<0){
		for(size_t index=0;index<ARRAY_SIZE(paths);index++){
			int readable=open(paths[index],O_RDONLY);
			if(readable<0)continue;
			close(readable);
			check(false,"PCI numa_node is writable when the Linux path exists");
			return;
		}
		return;
	}
	got=read(fd,text,sizeof(text)-1);
	if(got<=0){
		check(false,"PCI numa_node reads as a decimal Linux value");
		close(fd);
		return;
	}
	text[got]=0;
	original=(int)strtol(text,NULL,10);
	snprintf(restore,sizeof(restore),"%d\n",original);
	check(!strcmp(text,restore),"PCI numa_node reads as a decimal Linux value");
	check(lseek(fd,0,SEEK_SET)>=0&&write(fd,"+0\n",3)==3&&
		lseek(fd,0,SEEK_SET)>=0&&read(fd,text,sizeof(text)-1)==2&&
		!strncmp(text,"0\n",2),
		"PCI numa_node accepts Linux base-0 stores");
	check(lseek(fd,0,SEEK_SET)>=0&&write(fd,"-1\n",3)==3&&
		lseek(fd,0,SEEK_SET)>=0&&read(fd,text,sizeof(text)-1)==3&&
		!strncmp(text,"-1\n",3),
		"CAP_SYS_ADMIN can override PCI numa_node like Linux");
	(void)lseek(fd,0,SEEK_SET);
	(void)write(fd,restore,strlen(restore));
	close(fd);
}

static void test_views(unsigned nodes){
	static char text[32768],cpus[8192];
	char target[128];
	unsigned cpu_width=0;
	const char*mask_names[]={"possible","online","has_cpu","has_memory",
		"has_normal_memory","has_generic_initiator"};
	for(size_t index=0;index<ARRAY_SIZE(mask_names);index++){
		char path[128];
		snprintf(path,sizeof(path),"/sys/devices/system/node/%s",
			mask_names[index]);
		ssize_t length=read_text(path,text,sizeof(text));
		check(length>0&&linux_node_list(text),
			"sysfs node masks follow Linux nodemask grammar");
	}
	const char*stat_names[]={"meminfo","numastat","vmstat"};
	for(size_t index=0;index<ARRAY_SIZE(stat_names);index++){
		char path[128];
		snprintf(path,sizeof(path),"/sys/devices/system/node/node0/%s",
			stat_names[index]);
		check(read_text(path,text,sizeof(text))>0,
			"Linux NUMA node statistics files are readable");
	}
	if(read_text("/proc/cpuinfo",text,sizeof(text))>0)
		cpu_width=linux_cpu_width(text);
	check(read_text("/sys/devices/system/node/node0/cpumap",text,sizeof(text))>0&&
		linux_cpumap(text,cpu_width),
		"Linux NUMA cpumap uses runtime-width hexadecimal groups");
	check(read_text("/sys/devices/system/node/node0/meminfo",text,sizeof(text))>0&&
		strstr(text,"Node 0 MemTotal:       ")&&
		strstr(text,"Node 0 Active(anon):   ")&&
		strstr(text,"Node 0 GPUReclaim:     "),
		"Linux NUMA meminfo uses the complete padded field set");
	check(read_text("/sys/devices/system/node/node0/vmstat",text,sizeof(text))>0&&
		!strncmp(text,"nr_free_pages ",14)&&strstr(text,"numa_hit ")&&
		strstr(text,"nr_inactive_anon "),
		"Linux NUMA vmstat keeps zone, NUMA and node counter sections");
	check(read_text("/sys/devices/system/node/node0/distance",text,sizeof(text))>0&&
		(nodes==1?strcmp(text,"10\n")==0:strcmp(text,"10 20\n")==0),
		"sysfs distances use online-node order");
	check(readlink("/sys/devices/system/node/node0/cpu0",target,
		sizeof(target))==strlen("../../cpu/cpu0")&&
		!memcmp(target,"../../cpu/cpu0",strlen("../../cpu/cpu0")),
		"sysfs links a node CPU entry to the Linux CPU target");
	for(unsigned node=0;node<nodes;node++){
		char path[128],expected[32];
		snprintf(path,sizeof(path),"/sys/devices/system/node/node%u/cpulist",node);
		if(read_text(path,cpus,sizeof(cpus))<=0){
			check(false,"read the node CPU membership list");
			continue;
		}
		snprintf(expected,sizeof(expected),"%u\n",node);
		char*next=cpus;
		while(*next>='0'&&*next<='9'){
			unsigned first=strtoul(next,&next,10),last=first;
			if(*next=='-')last=strtoul(next+1,&next,10);
			for(unsigned cpu=first;cpu<=last;cpu++){
				snprintf(path,sizeof(path),
					"/sys/devices/system/node/node%u/cpu%u",
					node,cpu);
				snprintf(expected,sizeof(expected),"../../cpu/cpu%u",cpu);
				ssize_t link_length=readlink(path,target,sizeof(target));
				check(link_length==(ssize_t)strlen(expected)&&
					!memcmp(target,expected,(size_t)link_length),
					"node views retain every possible CPU link including offline CPUs");
				snprintf(path,sizeof(path),
					"/sys/devices/system/cpu/cpu%u/node%u",cpu,node);
				snprintf(expected,sizeof(expected),"../../node/node%u",node);
				link_length=readlink(path,target,sizeof(target));
				check(link_length==(ssize_t)strlen(expected)&&
					!memcmp(target,expected,(size_t)link_length),
					"CPU views retain node membership links while offline");
			}
			if(*next!=',')break;
			next++;
		}
	}
	check(read_text("/proc/self/status",text,sizeof(text))>0&&
		strstr(text,"Mems_allowed:\t")&&strstr(text,"Mems_allowed_list:\t"),
		"proc status reports the effective memory nodes");
	check(read_text("/proc/self/numa_maps",text,sizeof(text))>0&&
		strstr(text,"kernelpagesize_kB="),
		"proc numa_maps describes the process mappings");
}

static bool policy_is(unsigned mode,uint64_t bit){
	uint64_t mask[4]={0};
	int value=-1;
	if(get_policy(&value,mask,256,0,0))return false;
	return value==(int)mode&&mask[0]==bit&&!mask[1]&&!mask[2]&&!mask[3];
}

static void test_affinity(unsigned nodes){
	uint64_t mask[4]={0},saved[4]={0},one[4]={0};
	unsigned cpu=0,node=0;int status=0;
	intn_t got;
	pid_t child;
	got=syscall(SYS_SCHED_GETAFFINITY,0,sizeof(saved),(uintn_t)saved,0,0,0);
	check(got>0&&!(got%sizeof(uint64_t)),
		"sched_getaffinity returns the kernel CPU mask size");
	while(cpu<256&&!(saved[cpu/64]&(1ULL<<(cpu%64))))cpu++;
	check(cpu<256,"the affinity mask is nonempty");
	check(syscall(SYS_GETCPU,(uintn_t)&cpu,(uintn_t)&node,0,0,0,0)==0&&
		cpu<256&&(nodes==1?node==0:node<256),"getcpu reports a valid CPU and node");
	one[cpu/64]=1ULL<<(cpu%64);
	check(syscall(SYS_SCHED_SETAFFINITY,0,sizeof(one),(uintn_t)one,0,0,0)==0,
		"sched_setaffinity accepts one online CPU");
	memset(mask,0,sizeof(mask));
	got=syscall(SYS_SCHED_GETAFFINITY,0,sizeof(mask),(uintn_t)mask,0,0,0);
	check(got>0&&mask[cpu/64]==one[cpu/64]&&!mask[(cpu/64)^1],
		"and reports the narrowed mask");
	child=fork();
	if(child==0){
		memset(mask,0,sizeof(mask));
		if(syscall(SYS_SCHED_GETAFFINITY,0,sizeof(mask),(uintn_t)mask,0,0,0)<=0)
			_exit(1);
		_exit(mask[cpu/64]==one[cpu/64]?0:2);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"a new task inherits its parent affinity");
	memset(mask,0,sizeof(mask));
	check(syscall(SYS_SCHED_SETAFFINITY,0,sizeof(mask),(uintn_t)mask,0,0,0)==-EINVAL,
		"an empty affinity is rejected");
	check(syscall(SYS_SCHED_SETAFFINITY,0,sizeof(saved),(uintn_t)saved,0,0,0)==0,
		"the original affinity is restored");
}

static void test_masks(void){
	uint64_t mask[4]={0};
	int value=-1;
	unsigned nodes=allowed_nodes(mask);
	check(nodes>=1&&(mask[0]&1),"the current memory-node mask is available");
	check(set_policy(MPOL_PREFERRED,NULL,0)==0,"a null mask clears the thread policy");
	check(policy_is(MPOL_LOCAL,0),"and reads back as local with an empty mask");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)1,0)==-EINVAL,
		"maxnode zero with a non-null mask is rejected");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)1,64)==-EFAULT,
		"an unreadable input mask reports EFAULT");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)1,32770)==-EINVAL,
		"an input mask larger than the bitmap page is rejected");
	mask[0]=1ULL<<63;
	check(set_policy(MPOL_BIND,mask,64)==-EINVAL,
		"a set bit outside the bounded mask is rejected");
	mask[0]=0;
	check(get_policy(&value,(uint64_t*)1,256,0,0)==-EFAULT,
		"an unreadable output mask reports EFAULT");
	check(get_policy(&value,mask,256,1,0)==-EINVAL,
		"a non-address argument without MPOL_F_ADDR is rejected");
	check(get_policy(&value,mask,256,0,MPOL_F_NODE)==-EINVAL,
		"MPOL_F_NODE without an interleave policy is rejected");
	check(get_policy(&value,mask,1,0,0)==-(nodes>1?EINVAL:0),
		"output maxnode follows the highest online node number");
}

static void test_node_mask_bounds(void){
	uint64_t mask[64]={0};
	unsigned char*pages=mmap(NULL,3*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	unsigned char*output=mmap(NULL,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	uint64_t*unaligned;
	int value=-1;
	if(pages==MAP_FAILED||output==MAP_FAILED){
		check(false,"map buffers for nodemask bound tests");
		if(pages!=MAP_FAILED)munmap(pages,3*PAGE_SIZE);
		return;
	}
	check(mprotect(pages+2*PAGE_SIZE,PAGE_SIZE,PROT_NONE)==0,
		"protect the page after the nodemask test buffer");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)1,0)==-EINVAL,
		"maxnode zero is one past the exclusive bitmap bound");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)1,1)==0,
		"maxnode one leaves an empty mask without touching user memory");
	mask[0]=1ULL<<61;
	check(set_policy(MPOL_PREFERRED,mask,63)==0,
		"maxnode 63 includes node 61");
	mask[0]=1ULL<<62;
	check(set_policy(MPOL_PREFERRED,mask,63)==0,
		"maxnode 63 truncates node 62 from the last word");
	check(set_policy(MPOL_PREFERRED,mask,64)==0,
		"maxnode 64 includes node 62");
	check(set_policy(MPOL_PREFERRED,mask,65)==0,
		"maxnode 65 includes node 62");
	mask[0]=1ULL<<63;
	check(set_policy(MPOL_PREFERRED,mask,64)==0,
		"maxnode 64 truncates node 63 from the last word");
	check(set_policy(MPOL_PREFERRED,mask,65)==0,
		"maxnode 65 includes node 63");
	memset(mask,0,sizeof(mask));
	mask[3]=1ULL<<63;
	check(set_policy(MPOL_PREFERRED,mask,256)==0,
		"maxnode 256 truncates node 255 from the last word");
	check(set_policy(MPOL_PREFERRED,mask,257)==0,
		"maxnode 257 includes node 255");
	memset(mask,0,sizeof(mask));
	mask[46]=1ULL<<56;
	check(set_policy(MPOL_PREFERRED,mask,4096)==-EINVAL,
		"a bit above the supported node range is rejected");
	check(set_policy(MPOL_PREFERRED,mask,3001)==-EINVAL,
		"an unsupported high bit is rejected before its word bound");
	check(set_policy(MPOL_PREFERRED,mask,3002)==-EINVAL,
		"an unsupported high bit is rejected regardless of maxnode");
	memset(mask,0,sizeof(mask));
	check(set_policy(MPOL_PREFERRED,(uint64_t*)output,32768)==0,
		"maxnode at one bitmap page is accepted");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)output,32769)==0,
		"maxnode one past the bitmap page follows the low word bound");
	check(set_policy(MPOL_PREFERRED,(uint64_t*)output,32770)==-EINVAL,
		"maxnode beyond one bitmap page is rejected");

	unaligned=(uint64_t*)(pages+PAGE_SIZE-4);
	mask[0]=1;
	memcpy(unaligned,mask,sizeof(*mask));
	check(set_policy(MPOL_BIND,unaligned,65)==0,
		"an unaligned input mask is copied bytewise");
	check(get_policy(&value,unaligned,64,0,0)==0,
		"an unaligned output mask is copied bytewise");
	check(mprotect(pages+PAGE_SIZE,PAGE_SIZE,PROT_NONE)==0,
		"protect the page after an unaligned mask");
	check(set_policy(MPOL_BIND,unaligned,65)==-EFAULT,
		"an input mask crossing into an unreadable page reports EFAULT");

	memset(mask,0,sizeof(mask));
	check(get_policy(&value,unaligned,65,0,0)==-EFAULT,
		"an output mask crossing into an unreadable page reports EFAULT");
	check(get_policy(&value,(uint64_t*)output,32769,0,0)==0,
		"an output mask at the bitmap page bound is accepted");
	check(get_policy(&value,(uint64_t*)output,32770,0,0)==-EINVAL,
		"an output mask beyond one page is rejected");
	munmap(pages,3*PAGE_SIZE);
	munmap(output,2*PAGE_SIZE);
	set_policy(MPOL_DEFAULT,NULL,0);
}

static bool mask_equal(const uint64_t*left,const uint64_t*right){
	for(unsigned i=0;i<4;i++)if(left[i]!=right[i])return false;
	return true;
}

static bool mask_empty(const uint64_t*mask){
	return !mask[0]&&!mask[1]&&!mask[2]&&!mask[3];
}

static void test_get_mempolicy_flags(unsigned nodes){
	uint64_t allowed[4]={0},one[4]={0},got[4];
	unsigned node0=0,node1=0,seen=0,limit=0;
	unsigned char*p;
	int value=-1,resident=-1;
	if(!nodes)return;
	allowed_nodes(allowed);
	for(unsigned nid=0;nid<256;nid++)if(allowed[nid/64]&(1ULL<<(nid%64))){
		if(!seen)node0=nid;
		else if(seen==1)node1=nid;
		seen++;
		limit=nid+1;
	}
	one[node0/64]=1ULL<<(node0%64);
	p=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(p==MAP_FAILED){
		check(false,"map a page for get_mempolicy flag tests");
		return;
	}
	check(set_policy(MPOL_BIND,one,64)==0,
		"set a task policy for get_mempolicy flag tests");
	memset(got,0,sizeof(got));
	check(get_policy(&value,got,256,0,0)==0&&value==MPOL_BIND&&
		mask_equal(got,one),"the no-flag query returns the task policy mask");
	check(get_policy(&value,got,256,1,0)==-EINVAL,
		"a nonzero addr without MPOL_F_ADDR is rejected");
	memset(got,0xff,sizeof(got));
	check(get_policy(&value,got,256,(uintn_t)p,MPOL_F_ADDR)==0&&
		value==MPOL_DEFAULT&&mask_empty(got),
		"MPOL_F_ADDR reports a default policy with an empty mask");
	check(bind_policy(p,PAGE_SIZE,MPOL_BIND,one,64,0)==0,
		"bind a page for MPOL_F_ADDR queries");
	memset(got,0,sizeof(got));
	check(get_policy(&value,got,256,(uintn_t)p,MPOL_F_ADDR)==0&&
		value==MPOL_BIND&&mask_equal(got,one),
		"MPOL_F_ADDR returns the VMA policy mask");
	*p=0x5a;
	memset(got,0xff,sizeof(got));
	check(get_policy(&value,got,256,(uintn_t)p,
		MPOL_F_ADDR|MPOL_F_NODE)==0&&value>=0&&mask_equal(got,one),
		"MPOL_F_ADDR|MPOL_F_NODE also returns the policy mask");
	resident=value;
	check(resident==(int)node0,
		"MPOL_F_ADDR|MPOL_F_NODE reports the resident node");
	check(set_policy(MPOL_INTERLEAVE,one,64)==0,
		"set an interleave policy for MPOL_F_NODE");
	memset(got,0xff,sizeof(got));
	check(get_policy(&value,got,256,0,MPOL_F_NODE)==0&&
		value==(int)node0&&mask_equal(got,one),
		"MPOL_F_NODE returns the next node and the policy mask");
	memset(got,0,sizeof(got));
	check(get_policy(&value,got,256,1,MPOL_F_MEMS_ALLOWED)==0&&
		value==MPOL_DEFAULT&&mask_equal(got,allowed),
		"MPOL_F_MEMS_ALLOWED ignores addr and reports allowed memory");
	check(get_policy(&value,got,256,0,
		MPOL_F_MEMS_ALLOWED|MPOL_F_NODE)==-EINVAL&&
		get_policy(&value,got,256,0,
		MPOL_F_MEMS_ALLOWED|MPOL_F_ADDR)==-EINVAL&&
		get_policy(&value,got,256,0,
		MPOL_F_MEMS_ALLOWED|MPOL_F_ADDR|MPOL_F_NODE)==-EINVAL,
		"MPOL_F_MEMS_ALLOWED cannot combine with NODE or ADDR");
	check(get_policy(&value,got,256,0,8)==-EINVAL,
		"an unknown get_mempolicy flag is rejected");
	check(get_policy(&value,NULL,0,0,0)==0,
		"get_mempolicy accepts a null output mask");
	memset(got,0xff,sizeof(got));
	check(get_policy(NULL,got,256,0,0)==0&&mask_equal(got,one),
		"get_mempolicy accepts a null policy output");
	check(get_policy(&value,got,limit-1,0,0)==-EINVAL,
		"get_mempolicy rejects a mask below the node-id bound");
	if(nodes>1){
		uint64_t both[4]={0};
		both[node0/64]|=1ULL<<(node0%64);
		both[node1/64]|=1ULL<<(node1%64);
		check(set_policy(MPOL_PREFERRED,both,64)==0,
			"set a preferred policy with two allowed nodes");
		memset(got,0,sizeof(got));
		check(get_policy(&value,got,256,0,0)==0&&value==MPOL_PREFERRED&&
			mask_equal(got,one),
			"preferred output keeps only the first selected node");
	}
	munmap(p,PAGE_SIZE);
	set_policy(MPOL_DEFAULT,NULL,0);
}

static void test_modes(void){
	static const struct{
		unsigned mode,flags;
		bool empty_ok;
	}modes[]={
		{MPOL_PREFERRED,0,true},
		{MPOL_PREFERRED,MPOL_F_STATIC_NODES,false},
		{MPOL_PREFERRED,MPOL_F_RELATIVE_NODES,false},
		{MPOL_BIND,0,false},
		{MPOL_BIND,MPOL_F_STATIC_NODES,false},
		{MPOL_BIND,MPOL_F_RELATIVE_NODES,false},
		{MPOL_INTERLEAVE,0,false},
		{MPOL_INTERLEAVE,MPOL_F_STATIC_NODES,false},
		{MPOL_INTERLEAVE,MPOL_F_RELATIVE_NODES,false},
		{MPOL_PREFERRED_MANY,0,false},
		{MPOL_PREFERRED_MANY,MPOL_F_RELATIVE_NODES,false},
	};
	uint64_t mask[4]={0};
	mask[0]=1;
	for(size_t i=0;i<sizeof(modes)/sizeof(*modes);i++){
		char text[96];
		intn_t r=set_policy(modes[i].mode|modes[i].flags,mask,64);
		snprintf(text,sizeof(text),"mode %u flags 0x%x accepts a node",
			modes[i].mode,modes[i].flags);
		check(r==0,text);
		if(!r)check(policy_is(modes[i].mode|modes[i].flags,1),
			"and preserves the user mask");
		r=set_policy(modes[i].mode|modes[i].flags,NULL,0);
		snprintf(text,sizeof(text),"mode %u flags 0x%x handles an empty mask",
			modes[i].mode,modes[i].flags);
		check(r==(modes[i].empty_ok?0:-EINVAL),text);
	}
	check(set_policy(MPOL_LOCAL,NULL,0)==0&&policy_is(MPOL_LOCAL,0),
		"local policy is distinct from removing a policy");
	check(set_policy(MPOL_PREFERRED|MPOL_F_STATIC_NODES|MPOL_F_RELATIVE_NODES,mask,64)==-EINVAL,
		"static and relative masks are mutually exclusive");
	check(set_policy(6,mask,64)==-EINVAL,"an unimplemented weighted mode is rejected");
	check(set_policy(MPOL_DEFAULT,mask,64)==-EINVAL,"default policy rejects a nonempty mask");
	set_policy(MPOL_DEFAULT,NULL,0);
}

static void*thread_policy(void*arg){
	uint64_t mask=1;
	(void)arg;
	if(set_policy(MPOL_BIND,&mask,64))return (void*)1;
	if(!policy_is(MPOL_BIND,1))return (void*)2;
	return NULL;
}

static void test_lifetime(void){
	pthread_t thread;
	uint64_t mask=1;
	pid_t child;
	int status=0;
	check(set_policy(MPOL_PREFERRED,&mask,64)==0,
		"set a policy before fork and thread creation");
	child=fork();
	if(child==0)_exit(policy_is(MPOL_PREFERRED,1)?0:1);
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"fork inherits the thread policy");
	check(pthread_create(&thread,NULL,thread_policy,NULL)==0,"create a policy thread");
	void*result=NULL;
	pthread_join(thread,&result);
	check(!result,"a thread changes its own policy independently");
	check(policy_is(MPOL_PREFERRED,1),"and does not change the parent's policy");
	set_policy(MPOL_DEFAULT,NULL,0);
}

static void test_vma(void){
	uint64_t mask=1;
	unsigned char*p=mmap(NULL,4*PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	int value=-1;
	uint64_t got[4]={0};
	if(p==MAP_FAILED){
		check(false,"map pages for VMA policy tests");
		return;
	}
	check(get_policy(&value,got,256,(uintn_t)p,MPOL_F_ADDR)==0&&value==MPOL_DEFAULT,
		"an unbound VMA reports default policy rather than the task policy");
	set_policy(MPOL_PREFERRED,&mask,64);
	check(get_policy(&value,got,256,(uintn_t)p,MPOL_F_ADDR)==0&&value==MPOL_DEFAULT,
		"MPOL_F_ADDR does not substitute the thread policy");
	check(bind_policy(p+PAGE_SIZE,PAGE_SIZE,MPOL_BIND,&mask,64,0)==0,
		"bind a one-page interval inside a VMA");
	check(get_policy(&value,got,256,(uintn_t)p,MPOL_F_ADDR)==0&&value==MPOL_DEFAULT,
		"the rest of the split VMA keeps its old policy");
	check(get_policy(&value,got,256,(uintn_t)p+PAGE_SIZE,MPOL_F_ADDR)==0&&value==MPOL_BIND,
		"the bound interval reports its policy");
	check(bind_policy(p,4*PAGE_SIZE,MPOL_DEFAULT,NULL,0,MPOL_MF_STRICT)==0,
		"default policy may cross a hole and clears VMA policies");
	check(munmap(p+PAGE_SIZE,PAGE_SIZE)==0&&
		bind_policy(p,3*PAGE_SIZE,MPOL_BIND,&mask,64,0)==-ENOMEM,
		"a non-default binding across a hole reports ENOMEM");
	check(bind_policy(p,3*PAGE_SIZE,MPOL_DEFAULT,NULL,0,0)==0,
		"default binding across the same hole succeeds");
	check(bind_policy((void*)1,0,MPOL_DEFAULT,NULL,0,0)==-EINVAL,
		"mbind rejects a non-page-aligned address even for a zero length");
	check(bind_policy(p,0,6,&mask,64,0)==-EINVAL,
		"mbind validates the mode before a zero length");
	check(bind_policy(p,0,MPOL_BIND,(uint64_t*)1,64,0)==-EFAULT,
		"mbind reads the mask before a zero length");
	check(bind_policy((void*)(UINTPTR_MAX-PAGE_SIZE+1),PAGE_SIZE,MPOL_DEFAULT,NULL,0,0)<0,
		"mbind rejects an overflowing range");
	check(munmap(p,4*PAGE_SIZE)==0,"release the policy test range");
	set_policy(MPOL_DEFAULT,NULL,0);
}

static void test_residency(unsigned nodes){
	uint64_t mask[4]={0};
	unsigned char*p=mmap(NULL,4*PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	int nodes_seen[4]={-1,-1,-1,-1};
	if(p==MAP_FAILED){
		check(false,"map pages for residency tests");
		return;
	}
	mask[0]=3;
	if(nodes>1)check(bind_policy(p,4*PAGE_SIZE,MPOL_INTERLEAVE,mask,64,0)==0,
		"bind a deterministic two-node interleave");
	for(unsigned i=0;i<4;i++){
		p[i*PAGE_SIZE]=1;
		check(get_policy(&nodes_seen[i],mask,256,
			(uintn_t)p+i*PAGE_SIZE,MPOL_F_ADDR|MPOL_F_NODE)==0,
			"query the resident node of a populated page");
	}
	if(nodes>1){
		check(nodes_seen[0]!=nodes_seen[1]&&nodes_seen[1]!=nodes_seen[2]&&
			nodes_seen[2]!=nodes_seen[3],
			"interleave selects nodes by page offset");
		check((nodes_seen[0]==0&&nodes_seen[2]==0&&nodes_seen[1]==1&&nodes_seen[3]==1)||
			(nodes_seen[0]==1&&nodes_seen[2]==1&&nodes_seen[1]==0&&nodes_seen[3]==0),
			"interleave visits both nodes evenly");
		unsigned char*relative=mmap(NULL,4*PAGE_SIZE,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		uint64_t relative_mask[4]={5,0,0,0};
		int relative_nodes[4]={-1,-1,-1,-1};
		if(relative==MAP_FAILED)check(false,"map a relative-mask range");
		else{
			check(bind_policy(relative,4*PAGE_SIZE,MPOL_INTERLEAVE|
				MPOL_F_RELATIVE_NODES,relative_mask,64,0)==0,
				"bind a non-contiguous relative node mask");
			for(unsigned i=0;i<4;i++){
				relative[i*PAGE_SIZE]=1;
				check(get_policy(&relative_nodes[i],mask,256,
					(uintn_t)relative+i*PAGE_SIZE,
					MPOL_F_ADDR|MPOL_F_NODE)==0,
					"query a page with a relative VMA policy");
			}
			check(relative_nodes[0]==0&&relative_nodes[2]==0&&
				relative_nodes[1]==1&&relative_nodes[3]==1,
				"relative masks fold onto the allowed node set");
			munmap(relative,4*PAGE_SIZE);
		}
	}else for(unsigned i=0;i<4;i++)check(nodes_seen[i]==0,"a UMA page is on node zero");
	void*moved=mremap(p,4*PAGE_SIZE,8*PAGE_SIZE,MREMAP_MAYMOVE);
	if(moved==MAP_FAILED)check(false,"remap a policy-bearing VMA");
	else{
		mask[0]=1;
		check(bind_policy(moved,4*PAGE_SIZE,MPOL_PREFERRED,mask,64,0)==0,
			"replacement policy on a remapped VMA");
		int value=-1;
		check(get_policy(&value,mask,256,(uintn_t)moved,MPOL_F_ADDR)==0&&
			value==MPOL_PREFERRED,
			"mremap preserves VMA policy metadata");
		munmap(moved,8*PAGE_SIZE);
	}
	set_policy(MPOL_DEFAULT,NULL,0);
}

static int opposite_node(unsigned node){
	return node?0:1;
}

static void test_move_pages_bounds(void){
	intn_t result=move_pages((void**)1,4097,NULL,(int*)1,0);
	check(result==-EFAULT,
		"move_pages reports a bad page array after accepting a large count");
}

static void test_move_pages_chunks(void){
	enum { count=17 };
	unsigned char*p=mmap(NULL,count*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	void*addresses[count];
	int nodes[count],status[count];
	intn_t result;
	if(p==MAP_FAILED){
		check(false,"map pages for move_pages chunk tests");
		return;
	}
	for(unsigned i=0;i<count;i++){
		p[i*PAGE_SIZE]=(unsigned char)i;
		addresses[i]=p+i*PAGE_SIZE;
		status[i]=-1;
	}
	check(move_pages(addresses,count,NULL,status,0)==0,
		"move_pages accepts a count crossing its processing chunk");
	for(unsigned i=0;i<count;i++){
		check(status[i]>=0,"move_pages reports every page across a chunk");
		nodes[i]=status[i];
		status[i]=-1;
	}
	check(move_pages(addresses,count,nodes,status,0)==0,
		"move_pages processes valid nodes across a chunk boundary");
	for(unsigned i=0;i<count;i++)check(status[i]==nodes[i],
		"move_pages copies statuses for every complete chunk");
	nodes[5]=-1;
	for(unsigned i=0;i<count;i++)status[i]=-777;
	result=move_pages(addresses,count,nodes,status,0);
	check(result==-ENODEV,
		"move_pages reports an invalid node after earlier entries");
	for(unsigned i=0;i<5;i++)check(status[i]>=0&&status[i]!=-777,
		"move_pages preserves statuses before an invalid node");
	for(unsigned i=5;i<count;i++)check(status[i]==-777,
		"move_pages leaves statuses after an invalid node untouched");
	check(munmap(p,count*PAGE_SIZE)==0,"release the move_pages chunk range");
}

static void test_move_pages(unsigned nodes){
	uint64_t mask[4]={0};
	unsigned char*p=mmap(NULL,4*PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	void*addresses[4];
	int target[4],status[4]={0};
	if(p==MAP_FAILED||nodes<2){
		check(p!=MAP_FAILED,"map pages for move_pages tests");
		if(p!=MAP_FAILED)munmap(p,4*PAGE_SIZE);
		return;
	}
	for(unsigned i=0;i<4;i++){
		p[i*PAGE_SIZE]=(unsigned char)(0x40+i);
		addresses[i]=p+i*PAGE_SIZE;
	}
	check(move_pages(addresses,4,NULL,status,0)==0,
		"move_pages reports resident nodes without moving");
	for(unsigned i=0;i<4;i++)check(status[i]>=0,"each resident page has a node");
	for(unsigned i=0;i<4;i++)target[i]=opposite_node((unsigned)status[i]);
	check(move_pages(addresses,4,target,status,MPOL_MF_MOVE)==0,
		"move_pages migrates private resident pages");
	for(unsigned i=0;i<4;i++)check(status[i]==target[i],"each moved page reports its target");
	for(unsigned i=0;i<4;i++)check(p[i*PAGE_SIZE]==(unsigned char)(0x40+i),
		"migration preserves page contents");
	memset(status,0,sizeof(status));
	check(move_pages(addresses,4,NULL,status,0)==0,
		"move_pages queries the nodes after migration");
	for(unsigned i=0;i<4;i++)check(status[i]==target[i],"residency reflects migrated pages");

	addresses[2]=(void*)(1ULL<<40);
	for(unsigned i=0;i<4;i++)target[i]=opposite_node((unsigned)status[i]);
	check(move_pages(addresses,4,target,status,MPOL_MF_MOVE)==0,
		"an unmapped page is a per-page status rather than a fatal error");
	check(status[2]==-ENOENT,"the unmapped page reports ENOENT");

	mask[0]=1ULL<<target[0];
	check(bind_policy(p,4*PAGE_SIZE,MPOL_BIND,mask,64,MPOL_MF_MOVE|MPOL_MF_STRICT)==0,
		"mbind MOVE migrates the range to its new policy");
	for(unsigned i=0;i<4;i++){
		int node=-1;
		check(get_policy(&node,mask,256,(uintn_t)p+i*PAGE_SIZE,
			MPOL_F_ADDR|MPOL_F_NODE)==0&&node==target[0],
			"mbind MOVE leaves every page on the bound node");
		check(p[i*PAGE_SIZE]==(unsigned char)(0x40+i),
			"mbind MOVE preserves page contents");
	}
	check(munmap(p,4*PAGE_SIZE)==0,"release the move_pages range");
	set_policy(MPOL_DEFAULT,NULL,0);
}

static void test_cow_migration(unsigned nodes){
	unsigned char*p;
	int node=-1,target;
	pid_t child;
	int status=0;
	if(nodes<2)return;
	p=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(nodes<2)return;
	if(p==MAP_FAILED){
		check(false,"map a COW page for migration");
		return;
	}
	*p=0x5a;
	check(get_policy(&node,NULL,0,(uintn_t)p,MPOL_F_ADDR|MPOL_F_NODE)==0&&node>=0,
		"query the node of a private page before fork");
	child=fork();
	if(child==0){
		*p=0xa5;
		_exit(*p==0xa5?0:1);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a forked writer creates and releases its COW copy");
	target=opposite_node((unsigned)node);
	void*page=p;
	int target_node=target,move_status=0;
	check(move_pages(&page,1,&target_node,&move_status,MPOL_MF_MOVE)==0,
		"a private COW page remains migratable after its sharer exits");
	check(*p==0x5a,"COW migration preserves the surviving parent contents");
	*p=0x3c;
	check(*p==0x3c,"the migrated COW mapping still accepts writes");
	munmap(p,PAGE_SIZE);
}

static void test_shared_migration(unsigned nodes){
	int ready[2],go[2];
	unsigned char*p;
	int node=-1,target,move_status=0;
	void*page;
	pid_t child;
	int status=0;
	if(nodes<2)return;
	p=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(p==MAP_FAILED||pipe(ready)||pipe(go)){
		check(false,"map and synchronize a shared migration page");
		if(p!=MAP_FAILED)munmap(p,PAGE_SIZE);
		return;
	}
	*p=0x75;
	check(get_policy(&node,NULL,0,(uintn_t)p,MPOL_F_ADDR|MPOL_F_NODE)==0&&node>=0,
		"query the node of a shared page");
	child=fork();
	if(child==0){
		close(ready[0]);
		close(go[1]);
		char byte=0;
		if(write(ready[1],&byte,1)!=1)_exit(2);
		if(read(go[0],&byte,1)!=1)_exit(3);
		_exit(*p==0x75?0:4);
	}
	close(ready[1]);
	close(go[0]);
	check(child>0,"fork a second mapper of the shared page");
	char byte=0;
	if(child>0&&read(ready[0],&byte,1)==1){
		target=opposite_node((unsigned)node);
		page=p;
		check(move_pages(&page,1,&target,&move_status,MPOL_MF_MOVE_ALL)==0,
			"move_pages MOVE_ALL migrates every shared alias");
		check(move_status==target,"the shared page reports its new node");
		byte=1;
		write(go[1],&byte,1);
	}
	close(ready[0]);
	close(go[1]);
	if(child>0)waitpid(child,&status,0);
	check(child>0&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"the second mapper sees valid data after the shared move");
	munmap(p,PAGE_SIZE);
}

static void migration_race_fault(int fd,unsigned char*inherited){
	munmap(inherited,4*PAGE_SIZE);
	for(unsigned i=0;i<300;i++){
		unsigned char*p=mmap(NULL,PAGE_SIZE,PROT_READ,MAP_SHARED,fd,0);
		if(p==MAP_FAILED)_exit(1);
		if(p[0]!=0x5a||munmap(p,PAGE_SIZE))_exit(2);
	}
	_exit(0);
}

static void migration_race_truncate(int fd,unsigned char*inherited){
	munmap(inherited,4*PAGE_SIZE);
	for(unsigned i=0;i<80;i++)
		if(ftruncate(fd,3*PAGE_SIZE)||ftruncate(fd,4*PAGE_SIZE))_exit(1);
	_exit(0);
}

static void test_migration_race(unsigned nodes){
	unsigned char*p;
	unsigned char*verify;
	void*page;
	int fd,node=-1,target,status=0,move_status=0;
	pid_t fault,trim;
	if(nodes<2)return;
	fd=memfd_create("ktest-numa-race",0);
	if(fd<0||ftruncate(fd,4*PAGE_SIZE)){
		check(false,"create a shared object for migration race tests");
		if(fd>=0)close(fd);
		return;
	}
	p=mmap(NULL,4*PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(p==MAP_FAILED){
		check(false,"map the migration race object");
		close(fd);
		return;
	}
	p[0]=0x5a;
	p[PAGE_SIZE]=0x3c;
	p[2*PAGE_SIZE]=0x1e;
	fault=fork();
	if(fault==0)migration_race_fault(fd,p);
	trim=fork();
	if(trim==0)migration_race_truncate(fd,p);
	page=p;
	for(unsigned i=0;i<200;i++){
		if(!get_policy(&node,NULL,0,(uintn_t)p,MPOL_F_ADDR|MPOL_F_NODE))
			target=node?0:1;
		else target=0;
		(void)move_pages(&page,1,&target,&move_status,MPOL_MF_MOVE_ALL);
	}
	check(fault>0&&waitpid(fault,&status,0)==fault&&WIFEXITED(status)&&
		!WEXITSTATUS(status),
		"concurrent shared faults and unmaps survive page migration");
	check(trim>0&&waitpid(trim,&status,0)==trim&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"concurrent shared truncation survives page migration");
	check(ftruncate(fd,4*PAGE_SIZE)==0,"restore the shared object size");
	verify=mmap(NULL,3*PAGE_SIZE,PROT_READ,MAP_SHARED,fd,0);
	if(verify==MAP_FAILED)
		check(false,"map the shared object after migration races");
	else{
		check(verify[0]==0x5a&&verify[PAGE_SIZE]==0x3c&&
			verify[2*PAGE_SIZE]==0x1e,
			"migration races preserve shared page contents");
		if(verify[0]!=0x5a||verify[PAGE_SIZE]!=0x3c||
			verify[2*PAGE_SIZE]!=0x1e)
			printf("  race contents %02x %02x %02x\n",
				verify[0],verify[PAGE_SIZE],verify[2*PAGE_SIZE]);
		munmap(verify,3*PAGE_SIZE);
	}
	munmap(p,4*PAGE_SIZE);
	close(fd);
}

static void test_migrate_pages_syscall(unsigned nodes){
	uint64_t old[4]={0},new[4]={0};
	unsigned char*p;
	int node=-1,target;
	if(nodes<2)return;
	p=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(p==MAP_FAILED){
		check(false,"map a page for migrate_pages");
		return;
	}
	*p=0x6d;
	if(get_policy(&node,NULL,0,(uintn_t)p,MPOL_F_ADDR|MPOL_F_NODE)||node<0){
		check(false,"query a page before migrate_pages");
		goto done;
	}
	target=opposite_node((unsigned)node);
	old[0]=1ULL<<node;
	new[0]=1ULL<<target;
	check(migrate_pages(old,new)>=0,"migrate_pages maps one source set to one target set");
	check(get_policy(&node,NULL,0,(uintn_t)p,MPOL_F_ADDR|MPOL_F_NODE)==0&&node==target,
		"migrate_pages moved pages from the old node set");
	check(*p==0x6d,"migrate_pages preserves page contents");
	done:
	munmap(p,PAGE_SIZE);
}

static void test_auxv(void){
	const unsigned char*random=(const unsigned char*)getauxval(AT_RANDOM);
	bool nonzero=false;
	for(unsigned i=0;random&&i<16;i++)nonzero|=random[i]!=0;
	check(random&&nonzero,"exec supplies AT_RANDOM bytes to libc");
}

void test_numa(void){
	test_auxv();
	uint64_t mask[4]={0};
	unsigned nodes;
	printf("ktest: numa\n");
	nodes=allowed_nodes(mask);
	if(!nodes){
		check(false,"read the effective memory-node mask");
		return;
	}
	test_masks();
	test_node_mask_bounds();
	test_get_mempolicy_flags(nodes);
	test_move_pages_permissions();
	test_cpuset_targets(nodes);
	test_cpuset_allocation(nodes);
	test_cpuset_mems_allowed(nodes);
	test_modes();
	test_views(nodes);
	test_pci_numa_node();
	test_affinity(nodes);
	test_lifetime();
	test_vma();
	test_residency(nodes);
	test_move_pages_bounds();
	test_move_pages_chunks();
	test_move_pages(nodes);
	test_cow_migration(nodes);
	test_shared_migration(nodes);
	test_migration_race(nodes);
	test_migrate_pages_syscall(nodes);
}
