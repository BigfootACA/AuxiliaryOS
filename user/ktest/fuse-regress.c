/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A wire peer independent of the native FUSE request dispatcher. */
#include<tests/wait.h>
#include<linux/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/capability.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include"restart.h"
extern void ktest_check(bool ok,const char*what);
#define check ktest_check
#define TARGET "/tmp/fuse-peer"
typedef struct peer_stats{
	unsigned init,opens,releases,flushes,lookups,forgets,accesses,interrupts,written,dirs,bad;
	unsigned getattr,reads,statfs,read_flags,write_flags;
	uint64_t read_offset,write_offset;
}peer_stats;
typedef struct wire_peer{
	int fd,event,stats;
	uint32_t hold;
	unsigned policy;
	bool held_init,created,run,paused;
	bool strict,flushed,saw_enodev;
	char access_mode;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	uint64_t size;
	fuse_attr delayed_attr;
	uint64_t init_unique;
	uint8_t*pending;
	peer_stats count;
}wire_peer;
typedef struct peer{pid_t pid;int command,event,stats;}peer;

static bool ready(int fd){struct pollfd item={.fd=fd,.events=POLLIN};return test_wait_poll(&item,1,-1)==1;}
static bool event(peer*p,char expected){char c=0;return ready(p->event)&&read(p->event,&c,1)==1&&c==expected;}
static void notice(wire_peer*p,char value){(void)write(p->event,&value,1);}
static void reply(wire_peer*p,uint64_t unique,int error,const void*body,size_t length){
	fuse_out_header header={.len=sizeof(header)+length,.unique=unique,.error=-error};
	struct iovec vec[2]={{.iov_base=&header,.iov_len=sizeof(header)},{.iov_base=(void*)body,.iov_len=length}};
	if(writev(p->fd,vec,length?2:1)!=(ssize_t)header.len&&p->policy<5)p->count.bad++;
}
static fuse_attr attr(wire_peer*p,uint64_t ino){
	return (fuse_attr){.ino=ino,.mode=ino==1?S_IFDIR|0755:p->mode,.size=p->size,
		.uid=ino==1?0:p->uid,.gid=ino==1?0:p->gid,.nlink=1,.blksize=4096};
}
static void init_reply(wire_peer*p){
	fuse_init_out out={.major=7,.minor=31,.max_write=61440,.max_pages=1,
		.flags=FUSE_MAX_PAGES|FUSE_BIG_WRITES|
			(p->policy==7?FUSE_DO_READDIRPLUS:0)};
	reply(p,p->init_unique,0,&out,sizeof(out));p->held_init=false;
}
static void process(wire_peer*p,const fuse_in_header*in){
	const void*body=in+1;
	if(in->opcode==p->hold){
		memcpy(p->pending,in,in->len);
		if(p->policy>=3){p->delayed_attr=attr(p,in->nodeid);p->hold=0;}
		notice(p,'H');return;
	}
	switch(in->opcode){
		case FUSE_INIT:
			p->count.init++;p->init_unique=in->unique;
			if(in->uid||in->gid||in->pid)p->count.bad++;
			notice(p,'I');if(!p->held_init)init_reply(p);break;
		case FUSE_GETATTR:{
			fuse_attr_out out={.attr=attr(p,in->nodeid),.attr_valid=p->policy>=3?600:0};
			p->count.getattr++;reply(p,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_SETATTR:{
			const fuse_setattr_in*set=body;
			if(p->policy==4&&(set->valid&FATTR_MODE)){reply(p,in->unique,EPERM,NULL,0);break;}
			if(set->valid&FATTR_MODE)p->mode=(p->mode&S_IFMT)|(set->mode&07777);
			if(set->valid&FATTR_UID)p->uid=set->uid;
			if(set->valid&FATTR_GID)p->gid=set->gid;
			if(set->valid&FATTR_SIZE)p->size=set->size;
			fuse_attr_out out={.attr=attr(p,in->nodeid),.attr_valid=600};
			reply(p,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_LOOKUP:{
			if(p->policy==16){
				p->count.lookups++;
				fuse_entry_out out={.nodeid=2,.generation=1,.attr=attr(p,2)};
				reply(p,in->unique,0,&out,sizeof(out));break;
			}
			if(!p->created||strcmp(body,"file")){reply(p,in->unique,ENOENT,NULL,0);break;}
			fuse_entry_out out={.nodeid=2,.generation=1,.attr=attr(p,2),.attr_valid=p->policy>=3?600:0};
			if(p->policy==11)out.nodeid=0;
			if(out.nodeid)p->count.lookups++;
			if(p->policy==5){uint8_t bad[sizeof(out)+1];memcpy(bad,&out,sizeof(out));bad[sizeof(out)]=0;
				reply(p,in->unique,0,bad,sizeof(bad));
			}else reply(p,in->unique,0,&out,sizeof(out));
			break;
		}
		case FUSE_CREATE:{
			struct{fuse_entry_out entry;fuse_open_out open;}out={
				.entry={.nodeid=2,.generation=1,.attr=attr(p,2)},.open={.fh=42}};
			if(p->policy==8)out.entry.nodeid=0;
			else if(p->policy==9)out.entry.nodeid=FUSE_ROOT_ID;
			else if(p->policy==10)out.entry.attr.mode=S_IFDIR|0755;
			p->created=true;p->flushed=false;p->count.opens++;p->count.lookups++;
			if(p->policy==6){uint8_t bad[sizeof(out)+1];memcpy(bad,&out,sizeof(out));bad[sizeof(out)]=0;
				reply(p,in->unique,0,bad,sizeof(bad));
			}else reply(p,in->unique,0,&out,sizeof(out));
			break;
		}
		case FUSE_OPEN:case FUSE_OPENDIR:{
			fuse_open_out out={.fh=42};p->flushed=false;p->count.opens++;reply(p,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_READ:{
			const fuse_read_in*read=body;
			p->count.reads++;
			p->count.read_flags=read->flags;p->count.read_offset=read->offset;
			if(read->fh!=42||read->size>4096)p->count.bad++;
			char*data=calloc(1,read->size?:1);
			if(p->policy==15)for(unsigned i=0;i<read->size;i++)data[i]='a'+(read->offset+i)%26;
			reply(p,in->unique,0,data,read->size);free(data);break;
		}
		case FUSE_READDIR:
			if(((const fuse_read_in*)body)->size>4096)p->count.bad++;
			if(p->policy==16){
				const fuse_read_in*read=body;
				uint8_t*buffer=calloc(1,4096);size_t used=0;
				if(!buffer){reply(p,in->unique,ENOMEM,NULL,0);break;}
				for(uint64_t index=read->offset;index<5000;index++){
					char name[16];int length=snprintf(name,sizeof(name),"entry-%04lu",(unsigned long)index);
					size_t size=FUSE_REC_ALIGN(FUSE_NAME_OFFSET+(size_t)length);
					if(size>read->size-used||size>4096-used)break;
					fuse_dirent*entry=(void*)(buffer+used);
					*entry=(fuse_dirent){.ino=index+100,.off=index+1,.namelen=(uint32_t)length,.type=8};
					memcpy(entry->name,name,length);used+=size;
				}
				p->count.dirs++;reply(p,in->unique,0,buffer,used);free(buffer);break;
			}
			p->count.dirs++;reply(p,in->unique,0,NULL,0);break;
		case FUSE_READDIRPLUS:{
			uint8_t buffer[512]={0};fuse_direntplus*entry=(void*)buffer;
			entry->entry_out=(fuse_entry_out){.nodeid=2,.generation=1,.attr=attr(p,2)};
			entry->dirent=(fuse_dirent){.ino=2,.off=1,.namelen=4,.type=8};
			memcpy(entry->dirent.name,"file",4);size_t used=FUSE_DIRENTPLUS_SIZE(entry);
			p->count.lookups++;buffer[used]=0;reply(p,in->unique,0,buffer,used+1);break;
		}
		case FUSE_WRITE:{
			const fuse_write_in*write=body;fuse_write_out out={.size=write->size};
			p->count.write_flags=write->flags;p->count.write_offset=write->offset;
			if(p->size<write->offset+write->size)p->size=write->offset+write->size;
			if(write->fh!=42||write->size>4096)p->count.bad++;
			p->count.written+=write->size;reply(p,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_FLUSH:
			if(((const fuse_flush_in*)body)->fh!=42)p->count.bad++;
			p->flushed=true;p->count.flushes++;reply(p,in->unique,0,NULL,0);break;
		case FUSE_RELEASE:case FUSE_RELEASEDIR:
			if((p->policy==6||(p->policy>=8&&p->policy<=10))&&(!in->nodeid||in->nodeid==FUSE_ROOT_ID))p->count.bad++;
			if(((const fuse_release_in*)body)->fh!=42)p->count.bad++;
			if(p->strict&&!p->flushed)p->count.bad++;
			p->count.releases++;reply(p,in->unique,0,NULL,0);break;
		case FUSE_FORGET:
			if((p->policy==6||(p->policy>=8&&p->policy<=10))&&(!in->nodeid||in->nodeid==FUSE_ROOT_ID))p->count.bad++;
			if(p->strict&&p->count.opens!=p->count.releases)p->count.bad++;
			p->count.forgets+=((const fuse_forget_in*)body)->nlookup;break;
		case FUSE_ACCESS:
			p->count.accesses++;
			reply(p,in->unique,p->access_mode=='d'?EACCES:p->access_mode=='n'?ENOSYS:0,NULL,0);break;
		case FUSE_INTERRUPT:
			p->count.interrupts++;
			if(((const fuse_interrupt_in*)body)->unique!=((fuse_in_header*)p->pending)->unique)p->count.bad++;
			if(p->policy==1&&p->count.interrupts==1){reply(p,in->unique,EAGAIN,NULL,0);notice(p,'J');}
			else{reply(p,in->unique,p->policy==2?ENOSYS:0,NULL,0);notice(p,'K');}
			break;
		case FUSE_STATFS:{
			fuse_statfs_out out={.st={.bsize=4096,.frsize=4096,.namelen=255}};
			p->count.statfs++;
			reply(p,in->unique,0,&out,sizeof(out));break;
		}
		case FUSE_DESTROY:reply(p,in->unique,0,NULL,0);p->run=false;break;
		default:reply(p,in->unique,ENOSYS,NULL,0);break;
	}
}
static void peer_loop(int command,int eventfd,int stats,bool allow,bool held,uint32_t hold,unsigned policy){
	wire_peer p={.fd=-1,.event=eventfd,.stats=stats,.run=true,.mode=S_IFREG|0444,
		.created=(policy<6||policy>10)&&hold!=FUSE_CREATE,.held_init=held,
		.hold=hold,.policy=policy,.strict=hold!=0&&policy!=14};
	p.size=8192;if(policy>=3){p.mode=S_IFREG|06777;p.uid=p.gid=1001;}
	if(policy==13)p.mode=S_IFREG|0600;
	uint8_t*input=malloc(65536);p.pending=calloc(1,65536);bool stopped=false;
	p.fd=open("/dev/fuse",O_RDWR|O_NONBLOCK);
	char options[160];snprintf(options,sizeof(options),"fd=%d,rootmode=40755,user_id=0,group_id=0%s%s",
		p.fd,allow?",allow_other":"",policy>=3?",default_permissions":"");
	if(!input||!p.pending||p.fd<0||mount("peer",TARGET,"fuse",0,options)<0)_exit(101);
	notice(&p,'R');
	while(p.run){
		struct pollfd items[2]={{.fd=command,.events=POLLIN},{.fd=p.paused?-1:p.fd,.events=POLLIN}};
		if(test_wait_poll(items,2,-1)<0){if(errno==EINTR)continue;break;}
		if(items[0].revents&POLLIN){
			char c;if(read(command,&c,1)!=1)break;
			if(c=='i')init_reply(&p);
			else if(c=='p'){
				p.hold=0;
				if(p.policy>=3&&((fuse_in_header*)p.pending)->opcode==FUSE_GETATTR){
					fuse_attr_out out={.attr=p.delayed_attr,.attr_valid=600};
					reply(&p,((fuse_in_header*)p.pending)->unique,0,&out,sizeof(out));
				}else process(&p,(void*)p.pending);
			}
			else if(c=='h'){p.hold=FUSE_GETATTR;notice(&p,'A');}
			else if(c=='w'){p.hold=FUSE_WRITE;notice(&p,'A');}
			else if(c=='s'){
				struct pollfd pending={.fd=p.fd,.events=POLLIN};
				while(poll(&pending,1,0)==1){ssize_t size=read(p.fd,input,65536);if(size<=0)break;process(&p,(void*)input);}
				(void)write(p.stats,&p.count,sizeof(p.count));
			}
			else if(c=='x'){p.mode=S_IFREG|0555;notice(&p,'A');}
			else if(c=='d'||c=='n'){p.access_mode=c;notice(&p,'A');}
			else if(c=='q')notice(&p,'A');
			else if(c=='t'||c=='r'){p.paused=c=='t';notice(&p,'A');}
			else if(c=='b')notice(&p,ready(p.fd)?'B':'N');
			else if(c=='z'){stopped=true;break;}
		}
		if(!p.paused&&(items[1].revents&POLLIN)){
			ssize_t size=read(p.fd,input,65536);
			if(size>0)process(&p,(void*)input);
			else if(size<0&&errno!=EAGAIN)break;
		}
		if(items[1].revents&(POLLHUP|POLLERR)){
			ssize_t size=read(p.fd,input,65536);
			if(size<0&&errno==ENODEV)p.saw_enodev=true;
			break;
		}
	}
	if(!stopped&&(policy==6||(policy>=8&&policy<=10)))while(1){
		char c;
		if(read(command,&c,1)!=1||c=='z')break;
		if(c=='s')(void)write(p.stats,&p.count,sizeof(p.count));
	}
	if(policy==12&&!p.saw_enodev)p.count.bad++;
	close(p.fd);free(input);free(p.pending);_exit(p.count.bad?102:0);
}
static peer start(bool allow,bool held,uint32_t hold,unsigned policy){
	peer p={.pid=-1};int command[2],events[2],stats[2];
	if(pipe(command)||pipe(events)||pipe(stats))return p;
	p.pid=fork();
	if(!p.pid){close(command[1]);close(events[0]);close(stats[0]);peer_loop(command[0],events[1],stats[1],allow,held,hold,policy);}
	close(command[0]);close(events[1]);close(stats[1]);
	p.command=command[1];p.event=events[0];p.stats=stats[0];
	if(p.pid<=0||!event(&p,'R')||!event(&p,'I')){
		if(p.pid>0){kill(p.pid,SIGKILL);waitpid(p.pid,NULL,0);}
		umount(TARGET);close(p.command);close(p.event);close(p.stats);p.pid=-1;
	}
	return p;
}
static void command(peer*p,char value){(void)write(p->command,&value,1);}
static peer_stats snapshot(peer*p){
	peer_stats out={0};struct statfs st;
	check(statfs(TARGET,&st)==0,"wire peer reaches a request ordering barrier");
	command(p,'s');
	check(ready(p->stats)&&read(p->stats,&out,sizeof(out))==sizeof(out),"read independent opcode and reference counters");return out;
}
static peer_stats received(peer*p){
	peer_stats out={0};command(p,'s');
	check(ready(p->stats)&&read(p->stats,&out,sizeof(out))==sizeof(out),"read settled opcode and cleanup counters");return out;
}
static void stop(peer*p){
	int status=0;struct statfs st;
	check(statfs(TARGET,&st)==0,"background cleanup finishes before protocol peer unmount");
	check(umount(TARGET)==0,"unmount independent protocol peer");
	check(waitpid(p->pid,&status,0)==p->pid&&WIFEXITED(status)&&!WEXITSTATUS(status),"wire peer exits with valid fh and protocol state");
	close(p->command);close(p->event);close(p->stats);
}
static void ignore(int sig){(void)sig;}
static void handler(void){struct sigaction action={.sa_handler=ignore};sigemptyset(&action.sa_mask);sigaction(SIGUSR1,&action,NULL);}
static bool child_ok(pid_t child){int status=0;return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);}
static bool interrupted(pid_t child){
	test_wait_while(child>0){
		int status=0;
		if(waitpid(child,&status,WNOHANG)==child)return WIFEXITED(status)&&!WEXITSTATUS(status);
		kill(child,SIGUSR1);usleep(10000);
	}
	return false;
}
static bool reaped(pid_t child,int*status){
	test_wait_while(child>0){
		if(waitpid(child,status,WNOHANG)==child)return true;
		usleep(10000);
	}
	return false;
}

static void initialization(void){
	peer p=start(false,true,0,0);check(p.pid>0,"INIT is sent without any client or init callback readiness dependency");
	if(p.pid<0)return;
	pid_t denied=fork();
	if(!denied){struct statfs st;if(setgid(1001)||setuid(1001))_exit(1);_exit(statfs(TARGET,&st)<0&&errno==EACCES?0:2);}
	check(child_ok(denied),"unauthorized first statfs does not own or poison INIT");
	int results[2];pipe(results);pid_t waiter=fork();
	if(!waiter){
		close(results[0]);handler();write(results[1],"W",1);struct statfs st;int r=statfs(TARGET,&st);
		bool ok=r<0&&errno==EINTR;write(results[1],ok?"I":"B",1);_exit(ok?0:3);
	}
	close(results[1]);check(ready(results[0]),"initialization waiter publishes readiness");char c;read(results[0],&c,1);
	bool cancelled=false;
	test_wait_while(waiter>0&&!cancelled){
		kill(waiter,SIGUSR1);struct pollfd item={.fd=results[0],.events=POLLIN};
		if(poll(&item,1,100)==1){cancelled=read(results[0],&c,1)==1&&c=='I';break;}
	}
	check(cancelled,"the signal actually interrupts the INIT completion wait");
	if(!cancelled)command(&p,'i');
	check(child_ok(waiter),"a signal cancels only the client's INIT wait");close(results[0]);
	int directory[2];pipe(directory);pid_t listing=fork();
	if(!listing){
		close(directory[0]);write(directory[1],"W",1);
		int fd=open(TARGET,O_RDONLY|O_DIRECTORY);char buffer[256];
		int r=fd>=0?getdents64(fd,buffer,sizeof(buffer)):-1;
		if(fd>=0)close(fd);
		_exit(r>=0?0:4);
	}
	close(directory[1]);check(ready(directory[0]),"first directory access reaches initialization waiting");
	read(directory[0],&c,1);
	struct pollfd pending={.fd=directory[0],.events=POLLIN};
	if(cancelled)check(poll(&pending,1,100)==0,"first directory request waits for negotiated limits");
	if(cancelled)command(&p,'i');
	check(child_ok(listing),"first directory read completes after INIT negotiation");close(directory[0]);
	struct statfs st;
	check(statfs(TARGET,&st)==0,"owner accesses the same connection after interrupted initialization waiting");
	peer_stats stats=snapshot(&p);
	check(stats.dirs==1&&!stats.bad,"the first directory request respects max_pages=1 after asynchronous INIT");
	check(stats.init==1&&!stats.bad,"INIT is connection-owned and has no caller credentials");stop(&p);
}
static void identity(bool allow){
	peer p=start(allow,false,0,0);check(p.pid>0,"start identity policy wire peer");if(p.pid<0)return;
	for(unsigned field=0;field<6;field++){
		pid_t child=fork();
		if(!child){
			int r=field<3?setresuid(field==0?1001:0,field==1?1001:0,field==2?1001:0):
				setresgid(field==3?1001:0,field==4?1001:0,field==5?1001:0);
			struct statfs st;if(r)_exit(1);r=statfs(TARGET,&st);
			_exit(allow?(r?2:0):(r<0&&errno==EACCES?0:3));
		}
		check(child_ok(child),allow?"allow_other permits differing real/effective/saved identities":"default mount checks all six uid/gid identities");
	}
	stop(&p);
}
static void permissions(void){
	peer p=start(true,false,0,0);check(p.pid>0,"start execution and ACCESS wire peer");if(p.pid<0)return;
	for(unsigned executable=0;executable<2;executable++){
		if(executable){command(&p,'x');check(event(&p,'A'),"peer changes executable mode");}
		for(unsigned other=0;other<2;other++){
			pid_t child=fork();
			if(!child){
				if(other&&(setgid(1001)||setuid(1001)))_exit(1);
				int r=access(TARGET "/file",X_OK);
				if(executable?r!=0:!(r<0&&errno==EACCES))_exit(2);
				char*argv[]={TARGET "/file",NULL};execv(argv[0],argv);
				_exit(errno==(executable?ENOEXEC:EACCES)?0:3);
			}
			check(child_ok(child),"exec and access(X_OK) enforce inode execute bits for root and non-root");
		}
	}
	command(&p,'d');check(event(&p,'A'),"peer installs ACCESS denial");
	check(access(TARGET "/file",R_OK)<0&&errno==EACCES,"low-level FUSE_ACCESS can reject reads");
	check(access(TARGET "/file",W_OK)<0&&errno==EACCES,"low-level FUSE_ACCESS can reject writes");
	int fd=open(TARGET "/file",O_RDONLY);check(fd>=0,"ordinary OPEN keeps the daemon's normal access model");if(fd>=0)close(fd);
	command(&p,'n');check(event(&p,'A'),"peer reports ACCESS as unsupported");
	check(access(TARGET "/file",R_OK)==0,"ACCESS ENOSYS falls back successfully");peer_stats before=snapshot(&p);
	check(access(TARGET "/file",W_OK)==0,"cached ACCESS fallback succeeds");peer_stats after=snapshot(&p);
	check(after.accesses==before.accesses,"ENOSYS suppresses subsequent ACCESS opcodes");stop(&p);
}
static void open_permissions(void){
	peer p=start(true,false,0,13);check(p.pid>0,"start OPEN permission wire peer");if(p.pid<0)return;
	peer_stats before=snapshot(&p);pid_t child=fork();
	if(!child){if(setgid(1002)||setuid(1002))_exit(1);int fd=open(TARGET "/file",O_RDWR);_exit(fd<0&&errno==EACCES?0:2);}
	check(child_ok(child),"default_permissions rejects OPEN before a forbidden daemon request");
	peer_stats after=snapshot(&p);
	check(after.opens==before.opens&&after.releases==before.releases,
		"a denied OPEN reaches neither OPEN nor RELEASE on the wire");
	stop(&p);
}
static void unmount_without_destroy(void){
	peer p=start(true,false,0,12);check(p.pid>0,"start stopped-daemon unmount peer");if(p.pid<0)return;
	int status=0;
	check(!kill(p.pid,SIGSTOP)&&waitpid(p.pid,&status,WUNTRACED)==p.pid&&WIFSTOPPED(status),
		"stop the daemon before unmount");
	pid_t child=fork();
	if(!child)_exit(umount(TARGET)?2:0);
	check(child_ok(child),"local unmount does not wait for a stopped daemon to answer DESTROY");
	check(!kill(p.pid,SIGCONT),"resume the daemon after unmount");
	check(waitpid(p.pid,&status,0)==p.pid&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"the resumed daemon observes ENODEV and exits cleanly");
	close(p.command);close(p.event);close(p.stats);
}
static void delayed(uint32_t opcode,unsigned policy){
	peer p=start(false,false,opcode,policy);check(p.pid>0,"start a delayed operation wire peer");if(p.pid<0)return;
	int result[2];pipe(result);pid_t client=fork();
	if(!client){
		close(result[0]);handler();int flags=O_RDWR|(opcode==FUSE_CREATE?O_CREAT:0);
		int fd=open(TARGET "/file",flags,0644);bool ok=fd>=0;
		if(opcode==FUSE_FLUSH||opcode==FUSE_RELEASE)_exit(ok?0:1);
		if(ok&&opcode==FUSE_WRITE)ok=write(fd,"abc",3)==3;
		if(fd>=0)ok=close(fd)==0&&ok;
		if(ok)write(result[1],"D",1);
		_exit(ok?0:2);
	}
	close(result[1]);check(event(&p,'H'),"peer receives the operation before a client signal");
	if(client>0)kill(client,SIGUSR1);
	bool forced=opcode==FUSE_FLUSH||opcode==FUSE_RELEASE;
	if(forced){command(&p,'q');check(event(&p,'A'),"peer services control while forced cleanup remains pending");}
	else{
		if(policy==1)check(event(&p,'J'),"kernel accepts an EAGAIN interrupt reply and retries");
		check(event(&p,'K'),"peer receives a live interrupt request and replies to its identity");
	}
	int status=0;check(waitpid(client,&status,WNOHANG)==0,"a delivered operation or forced cleanup survives ordinary signals");
	command(&p,'p');
	if(!forced)check(ready(result[0]),"delayed operation result reaches the caller after the daemon reply");
	check(child_ok(client),"client receives committed OPEN/CREATE/WRITE results and completes exit cleanup");
	peer_stats stats=snapshot(&p);
	check(!stats.bad&&stats.opens==stats.releases&&stats.lookups==stats.forgets&&stats.flushes>0,
		"independent peer counts balanced fh, FLUSH, RELEASE and lookup lifetimes");
	check(forced?stats.interrupts==0:stats.interrupts==(policy==1?2U:1U),"cleanup is forced and interrupt replies retain their request state");
	if(opcode==FUSE_WRITE)check(stats.written==3,"interrupted delivered WRITE retains its successful side effect");
	close(result[0]);stop(&p);
}
static void ignored_signal(void){
	peer p=start(true,false,FUSE_GETATTR,0);check(p.pid>0,"start ignored-signal wire peer");if(p.pid<0)return;
	int result[2];pipe(result);pid_t child=fork();
	if(!child){
		close(result[0]);signal(SIGUSR2,SIG_IGN);write(result[1],"W",1);
		int fd=open(TARGET "/file",O_RDONLY);struct stat st;
		bool ok=fd>=0&&fstat(fd,&st)==0;if(fd>=0)close(fd);
		write(result[1],ok?"D":"E",1);_exit(ok?0:2);
	}
	close(result[1]);check(ready(result[0]),"signal waiter reaches the ignored-signal check");char c;read(result[0],&c,1);
	check(event(&p,'H'),"peer receives GETATTR before the ignored signal");kill(child,SIGUSR2);
	struct pollfd item={.fd=result[0],.events=POLLIN};
	check(poll(&item,1,100)==0,"an ignored signal does not return EINTR from GETATTR");
	command(&p,'p');check(child_ok(child),"GETATTR completes after the ignored signal");close(result[0]);stop(&p);
}
static void unsent_signal(bool handled){
	peer p=start(true,false,0,0);check(p.pid>0,"start unsent request signal peer");if(p.pid<0)return;
	peer_stats before=snapshot(&p);command(&p,'t');check(event(&p,'A'),"pause daemon reads before queuing STATFS");
	int result[2];pipe(result);pid_t child=fork();
	if(!child){
		close(result[0]);handler();struct statfs st;int r=statfs(TARGET,&st);
		write(result[1],r<0&&errno==EINTR?"I":"E",1);_exit(2);
	}
	close(result[1]);command(&p,'b');check(event(&p,'B'),"STATFS is queued but has not reached the daemon");
	if(handled){
		check(!kill(child,SIGUSR1),"post a handled signal to the unsent request");
		struct pollfd item={.fd=result[0],.events=POLLIN};
		check(poll(&item,1,100)==0,"a handled signal retains the unsent request until a reply or fatal signal");
	}
	check(!kill(child,SIGKILL),"post a fatal signal while the request remains unsent");
	int status=0;bool ended=reaped(child,&status);
	check(ended&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL,
		handled?"a later SIGKILL cancels the unsent request without a daemon reply":
		"SIGKILL cancels an unsent request without a daemon reply");
	command(&p,'r');check(event(&p,'A'),"resume reads after cancelling the request");
	if(!ended)waitpid(child,&status,0);
	peer_stats after=snapshot(&p);
	check(after.statfs==before.statfs+1&&after.interrupts==before.interrupts,
		"the cancelled request and its INTERRUPT are both absent from the daemon queue");
	close(result[0]);stop(&p);
}
static void flush_interrupt(void){
	peer p=start(true,false,FUSE_FLUSH,0);check(p.pid>0,"start delayed FLUSH peer");if(p.pid<0)return;
	pid_t child=fork();
	if(!child){
		handler();int fd=open(TARGET "/file",O_RDONLY);bool ok=fd>=0;
		if(fd>=0)ok=close(fd)==0&&ok;
		_exit(ok?0:2);
	}
	check(event(&p,'H'),"peer holds FLUSH before a handled signal");kill(child,SIGUSR1);
	check(event(&p,'K'),"a signalled FLUSH reaches the daemon as INTERRUPT");
	command(&p,'p');check(child_ok(child),"FLUSH completes after servicing its interrupt");
	peer_stats stats=snapshot(&p);check(stats.interrupts==1&&stats.flushes>0&&stats.opens==stats.releases,
		"FLUSH interrupt preserves fh and cleanup accounting");stop(&p);
}
static void unsent_flush(void){
	peer p=start(true,false,FUSE_FLUSH,0);check(p.pid>0,"start forced unsent FLUSH peer");if(p.pid<0)return;
	int trigger[2],result[2];pipe(trigger);pipe(result);pid_t child=fork();
	if(!child){
		close(trigger[1]);close(result[0]);int fd=open(TARGET "/file",O_RDONLY);char c;
		write(result[1],fd>=0?"R":"E",1);read(trigger[0],&c,1);
		_exit(fd>=0&&close(fd)==0?0:2);
	}
	close(trigger[0]);close(result[1]);char c=0;
	check(ready(result[0])&&read(result[0],&c,1)==1&&c=='R',"open the client handle before pausing daemon reads");
	command(&p,'t');check(event(&p,'A'),"pause reads before the client closes its handle");
	write(trigger[1],"C",1);command(&p,'b');check(event(&p,'B'),"FLUSH is queued but has not reached the daemon");
	check(!kill(child,SIGKILL),"post SIGKILL while FLUSH remains unsent");
	struct pollfd item={.fd=result[0],.events=POLLIN};
	check(poll(&item,1,100)==0,"fatal cleanup waits for the forced FLUSH");
	int status=0;bool ended=waitpid(child,&status,WNOHANG)==child;
	check(!ended,"SIGKILL cannot discard an unsent FLUSH");
	command(&p,'r');check(event(&p,'A'),"resume daemon reads for fatal cleanup");
	bool held=event(&p,'H');check(held,"the daemon receives FLUSH despite the fatal signal");
	if(held){
		check(event(&p,'K'),"the forced FLUSH still requests INTERRUPT");command(&p,'p');
	}
	if(!ended)ended=reaped(child,&status);
	check(ended&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL,
		"the fatal signal is delivered after the FLUSH reply");
	close(trigger[1]);close(result[0]);
	if(!ended){
		umount(TARGET);waitpid(child,NULL,0);waitpid(p.pid,NULL,0);
		close(p.command);close(p.event);close(p.stats);return;
	}
	peer_stats stats=snapshot(&p);
	check(stats.flushes==1&&stats.interrupts==1&&stats.opens==stats.releases&&!stats.bad,
		"fatal FLUSH preserves the interrupt and handle cleanup accounting");stop(&p);
}
static void release_background(void){
	peer p=start(true,false,FUSE_RELEASE,14);check(p.pid>0,"start background RELEASE peer");if(p.pid<0)return;
	int result[2];pipe(result);pid_t child=fork();
	if(!child){
		close(result[0]);handler();int fd=open(TARGET "/file",O_RDONLY);
		bool ok=fd>=0&&close(fd)==0;if(ok){write(result[1],"D",1);pause();}_exit(ok?0:2);
	}
	close(result[1]);check(event(&p,'H'),"peer holds RELEASE while close returns");
	struct pollfd item={.fd=result[0],.events=POLLIN};char c;
	check(test_wait_poll(&item,1,-1)==1&&read(result[0],&c,1)==1&&c=='D',
		"close does not wait for a local RELEASE reply");
	check(interrupted(child),"a handled signal after close remains deliverable while RELEASE is pending");
	command(&p,'p');peer_stats stats=snapshot(&p);
	check(stats.opens==stats.releases,"background RELEASE reply balances its fh");
	check(!stats.bad,"background RELEASE reply carries a valid fh");
	close(result[0]);stop(&p);
}
static void attribute_aliases(void){
	peer p=start(true,false,0,3);check(p.pid>0,"start long-timeout attribute peer");if(p.pid<0)return;
	int a=open(TARGET "/file",O_RDWR),b=open(TARGET "/file",O_RDWR);struct stat st;
	check(a>=0&&b>=0&&fstat(a,&st)==0&&st.st_uid==1001,"retain two descriptions with the original owner");
	peer_stats before=snapshot(&p);
	check(fstat(a,&st)==0&&fstat(a,&st)==0,"repeated fstat uses valid attributes");
	peer_stats after=snapshot(&p);check(before.getattr==after.getattr,"long attribute timeouts retain normal caching");
	check(b>=0&&fchown(b,1002,1002)==0,"chown changes ownership through the same mount");
	pid_t old=fork();
	if(!old){
		if(setgid(1001)||setuid(1001))_exit(1);
		bool mode=fchmod(a,0600)<0&&errno==EPERM;
		bool owner=fchown(a,(uid_t)-1,1001)<0&&errno==EPERM;
		_exit(mode&&owner?0:2);
	}
	check(child_ok(old),"the previous owner cannot fchmod or fchown a retained descriptor");
	check(fstat(a,&st)==0&&st.st_uid==1002&&st.st_gid==1002,"same-node ownership is coherent across descriptors");
	check(fchmod(b,0666)==0&&fstat(a,&st)==0&&(st.st_mode&07777)==0666,"chmod updates another descriptor within a long timeout");
	check(ftruncate(b,17)==0&&fstat(a,&st)==0&&st.st_size==17,"truncate updates another descriptor within a long timeout");
	check(pwrite(b,"x",1,31)==1&&fstat(a,&st)==0&&st.st_size==32,"WRITE invalidates all aliases of the changed size");
	check(write(a,"x",1)==1,"invalidate attributes before the delayed GETATTR");
	command(&p,'h');check(event(&p,'A'),"arm a GETATTR response captured before a modification");
	pid_t reader=fork();
	if(!reader){struct stat out;_exit(fstat(a,&out)==0&&(out.st_mode&07777)==0600&&out.st_size==19?0:3);}
	check(event(&p,'H'),"hold the earlier GETATTR while another descriptor changes attributes");
	check(fchmod(b,0600)==0&&ftruncate(b,19)==0,"commit mode and size while an older GETATTR remains in flight");
	command(&p,'p');check(child_ok(reader),"an older GETATTR cannot overwrite newer SETATTR attributes");
	check(fstat(b,&st)==0&&(st.st_mode&07777)==0600&&st.st_size==19,"new attributes survive the delayed response");
	if(a>=0)close(a);
	if(b>=0)close(b);
	stop(&p);
}
static void write_privileges(void){
	peer p=start(true,false,0,3);check(p.pid>0,"start writer credential and set-id peer");if(p.pid<0)return;
	int a=open(TARGET "/file",O_RDWR),b=open(TARGET "/file",O_RDWR);struct stat st;
	mode_t modes[]={04777,06777,02777,02666};
	check(a>=0&&b>=0&&fchown(b,0,0)==0,"use root-owned writable files for killpriv checks");
	for(unsigned method=0;method<4;method++)for(unsigned i=0;i<sizeof(modes)/sizeof(modes[0]);i++){
		check(fchmod(b,modes[i])==0&&fstat(a,&st)==0,"prime cached set-id attributes before non-root I/O");
		pid_t child=fork();
		if(!child){
			if(setgroups(0,NULL)||setgid(1001)||setuid(1001))_exit(1);
			struct iovec vec[2]={{.iov_base="a",.iov_len=1},{.iov_base="b",.iov_len=1}};
			ssize_t n=method==0?write(a,"x",1):method==1?pwrite(a,"x",1,3):
				method==2?writev(a,vec,2):ftruncate(a,0);
			ssize_t expected=method==2?2:method==3?0:1;
			_exit(n==expected?0:2);
		}
		check(child_ok(child),"non-root write pwrite writev and truncate complete after permission preparation");
		check(fstat(b,&st)==0&&(st.st_mode&07777)==(modes[i]&~06000),
			"writes clear SUID and SGID for a nonmember");
	}
	check(fchmod(b,06666)==0,"prepare FUSE set-id bits for a capable writer");
	pid_t capable=fork();
	if(!capable){
		struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
		struct __user_cap_data_struct caps[2]={
			{.effective=1U<<CAP_FSETID,.permitted=1U<<CAP_FSETID},{0}};
		if(prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL)||setgroups(0,NULL)||
			setresgid(1001,1001,1001)||setresuid(1001,1001,1001)||
			capset(&header,caps))_exit(1);
		_exit(write(a,"x",1)==1?0:2);
	}
	check(child_ok(capable)&&fstat(b,&st)==0&&(st.st_mode&07777)==06666,
		"CAP_FSETID preserves set-id bits on a FUSE write");
	if(a>=0)close(a);
	if(b>=0)close(b);
	stop(&p);
	p=start(true,false,0,4);check(p.pid>0,"start peer rejecting killpriv SETATTR");if(p.pid<0)return;
	a=open(TARGET "/file",O_RDWR);
	for(unsigned method=0;method<3;method++){
		pid_t child=fork();
		if(!child){
			if(setgid(1001)||setuid(1001))_exit(1);
			struct iovec vec={.iov_base="x",.iov_len=1};
			ssize_t n=method==0?write(a,"x",1):method==1?pwrite(a,"x",1,3):writev(a,&vec,1);
			_exit(n<0&&errno==EPERM?0:2);
		}
		check(child_ok(child),"killpriv failure returns the SETATTR error through every write interface");
	}
	peer_stats stats=snapshot(&p);check(!stats.written,"killpriv failure sends no WRITE and changes no data");
	if(a>=0)close(a);
	stop(&p);
}
static void dynamic_flags(void){
	peer p=start(true,false,0,3);check(p.pid>0,"start dynamic I/O flags peer");if(p.pid<0)return;
	int fd=open(TARGET "/file",O_RDWR),copy=fd<0?-1:dup(fd);char byte;
	check(fd>=0&&copy>=0,"dup shares the open description used by F_SETFL");
	for(unsigned set=0;set<2;set++){
		unsigned flags=O_RDWR|(set?0:O_APPEND|O_NONBLOCK);
		check(fcntl(copy,F_SETFL,flags)==0,"set and clear APPEND and NONBLOCK through dup");
		check(read(fd,&byte,1)==1&&write(fd,"x",1)==1,"ordinary read and write reach the wire peer");
		peer_stats stats=snapshot(&p);
		check(stats.read_flags==flags&&stats.write_flags==flags,"READ and WRITE carry the current shared description flags");
		struct stat st={0};off_t position=lseek(fd,0,SEEK_CUR);
		check(fstat(fd,&st)==0&&position>=0,"capture EOF and shared position before positioned I/O");
		check(pread(fd,&byte,1,7)==1&&pwrite(copy,"x",1,11)==1,"positioned I/O completes after F_SETFL");
		stats=snapshot(&p);
		uint64_t offset=flags&O_APPEND?(uint64_t)st.st_size:11;
		check(stats.read_flags==flags&&stats.write_flags==flags&&stats.read_offset==7&&stats.write_offset==offset&&
			lseek(fd,0,SEEK_CUR)==position,"positioned I/O carries current flags, honors APPEND and preserves position");
	}
	int read_only=open(TARGET "/file",O_RDONLY);struct iovec vec={.iov_base="x",.iov_len=1};
	check(read_only>=0&&writev(read_only,&vec,1)<0&&errno==EBADF,"writev reports EBADF for a read-only descriptor");
	if(read_only>=0)close(read_only);
	if(copy>=0)close(copy);
	if(fd>=0)close(fd);
	stop(&p);
}
static void mappings(void){
	int ordinary=open("/proc/version",O_RDONLY);
	void*shared=ordinary<0?MAP_FAILED:mmap(NULL,4096,PROT_READ,MAP_SHARED,ordinary,0);
	check(shared!=MAP_FAILED,"a non-FUSE filesystem without fs_map permits a read-only shared mapping");
	if(shared!=MAP_FAILED)munmap(shared,4096);
	if(ordinary>=0)close(ordinary);
	peer p=start(true,false,0,15);check(p.pid>0,"start file mapping peer");if(p.pid<0)return;
	int fd=open(TARGET "/file",O_RDWR),ro=open(TARGET "/file",O_RDONLY);
	peer_stats before=snapshot(&p);
	char*private=fd<0?MAP_FAILED:mmap(NULL,4096,PROT_READ,MAP_PRIVATE,fd,4096);
	check(private!=MAP_FAILED,"private FUSE mappings are accepted");
	if(private!=MAP_FAILED){
		check(private[0]=='a'+4096%26&&private[4095]=='a'+8191%26,
			"private faults read actual FUSE contents at the mapped offset");
		check(mprotect(private,4096,PROT_READ|PROT_WRITE)==0,
			"a private FUSE mapping can become writable");
		private[0]='!';check(private[0]=='!',"private writes update the mapped page");
		munmap(private,4096);
	}
	private=ro<0?MAP_FAILED:mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE,ro,0);
	check(private!=MAP_FAILED,"a read-only descriptor permits a writable private mapping");
	if(private!=MAP_FAILED){
		check(private[0]=='a',"a second private mapping reads the file contents");
		private[0]='?';munmap(private,4096);
	}
	for(unsigned i=0;i<2;i++){
		int backing=i?ro:fd;
		shared=backing<0?MAP_FAILED:mmap(NULL,4096,PROT_READ,MAP_SHARED,backing,0);
		check(shared!=MAP_FAILED,"FUSE permits a read-only shared mapping");
		if(shared!=MAP_FAILED){
			check(*(char*)shared=='a',"read-only shared faults read actual FUSE contents");
			check(mprotect(shared,4096,PROT_READ|PROT_WRITE)<0&&errno==EACCES,
				"mprotect cannot enable shared writes without writeback support");
			munmap(shared,4096);
		}
	}
	char data[2]={0};
	check(fd>=0&&pread(fd,data,1,4096)==1&&data[0]=='a'+4096%26&&
		pread(fd,data,1,0)==1&&data[0]=='a',"private writes leave the file contents unchanged");
	check(fd>=0&&lseek(fd,0,SEEK_CUR)==0,"mapping faults leave the descriptor position unchanged");
	peer_stats after=snapshot(&p);
	check(after.reads>=before.reads+4&&after.written==before.written,
		"mapping faults send READ and private writes send no WRITE");
	check(after.getattr==before.getattr,
		"mapping faults do not refresh FUSE attributes");
	check(fd>=0&&mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0)==MAP_FAILED&&errno==ENODEV,
		"shared writable FUSE mappings require writeback support");
	if(ro>=0)close(ro);
	if(fd>=0)close(fd);
	stop(&p);
}
static bool aborted(peer*p){
	struct statfs st;
	check(statfs(TARGET,&st)<0&&(errno==EPROTO||errno==ENOTCONN),
		"the aborted FUSE connection rejects subsequent requests");
	command(p,'z');
	bool exited=child_ok(p->pid);
	check(umount(TARGET)==0,"detach a protocol-aborted FUSE connection");
	close(p->command);close(p->event);close(p->stats);return exited;
}
static void malformed_replies(void){
	peer p=start(true,false,0,5);check(p.pid>0,"start LOOKUP trailing-payload peer");if(p.pid>0){
		int fd=open(TARGET "/file",O_RDONLY);
		check(fd<0&&(errno==EPROTO||errno==ENOTCONN),"malformed LOOKUP success aborts before desynchronized reuse");
		if(fd>=0)close(fd);
		check(aborted(&p),"LOOKUP peer sees the connection abort");
	}
	p=start(true,false,0,6);check(p.pid>0,"start CREATE trailing-payload peer");if(p.pid>0){
		int fd=open(TARGET "/file",O_CREAT|O_EXCL|O_RDWR,0600);
		check(fd<0,"malformed CREATE success aborts before leaking a handle");
		if(fd>=0)close(fd);
		check(aborted(&p),"CREATE peer sees the connection abort");
	}
	p=start(true,false,0,7);check(p.pid>0,"start partially malformed READDIRPLUS peer");if(p.pid>0){
		int fd=open(TARGET,O_RDONLY|O_DIRECTORY);char entries[512];
		check(fd>=0,"open directory before corrupt READDIRPLUS reply");
		if(fd>=0){(void)getdents64(fd,entries,sizeof(entries));close(fd);}
		check(aborted(&p),"READDIRPLUS peer sees the connection abort");
	}
	for(unsigned policy=8;policy<=10;policy++){
		p=start(true,false,0,policy);check(p.pid>0,"start invalid CREATE success peer");if(p.pid<0)continue;
		int fd=open(TARGET "/file",O_CREAT|O_EXCL|O_RDWR,0600);
		check(fd<0&&(errno==EPROTO||errno==ENOTCONN),"invalid CREATE node or type aborts before desynchronized use");
		if(fd>=0)close(fd);
		peer_stats stats=received(&p);
		check(policy==10?stats.releases==1:
			(stats.releases==0&&stats.forgets==0),"invalid CREATE cleanup never targets zero or root nodeids");
		check(aborted(&p),"invalid CREATE peer sees the connection abort");
	}
	p=start(true,false,0,11);check(p.pid>0,"start negative LOOKUP peer");if(p.pid>0){
		int fd=open(TARGET "/file",O_RDONLY);
		check(fd<0&&errno==ENOENT,"LOOKUP nodeid zero remains a valid negative entry");
		if(fd>=0)close(fd);
		struct statfs st;check(statfs(TARGET,&st)==0,"negative LOOKUP leaves the connection usable");
		stop(&p);
	}
}
static void writer_serialization(void){
	peer p=start(true,false,0,3);check(p.pid>0,"start write and chmod serialization peer");if(p.pid<0)return;
	int a=open(TARGET "/file",O_RDWR),b=open(TARGET "/file",O_RDWR),done[2],begun[2];
	if(pipe(done)||pipe(begun)){check(false,"allocate writer synchronization channels");goto out;}
	check(a>=0&&b>=0&&fchown(b,0,0)==0&&fchmod(b,06777)==0,"prepare root-owned set-id data for concurrent modification");
	command(&p,'w');check(event(&p,'A'),"hold WRITE after privilege bits have been cleared");
	pid_t writer=fork();
	if(!writer){
		if(setgid(1001)||setuid(1001))_exit(1);
		_exit(write(a,"x",1)==1?0:2);
	}
	check(event(&p,'H'),"writer reaches the daemon with its inode modification lock held");
	pid_t changer=fork();
	if(!changer){
		close(done[0]);close(begun[0]);write(begun[1],"B",1);
		bool ok=fchmod(b,04777)==0;write(done[1],ok?"Y":"N",1);_exit(ok?0:3);
	}
	close(done[1]);close(begun[1]);check(ready(begun[0]),"start chmod on an alias while WRITE is delivered");
	char c;read(begun[0],&c,1);struct pollfd item={.fd=done[0],.events=POLLIN};
	check(poll(&item,1,100)==0,"chmod waits until the pending WRITE finishes");
	command(&p,'p');bool wrote=child_ok(writer),changed=child_ok(changer);
	check(wrote&&changed,"write and subsequent chmod both finish after the original reply");
	struct stat st;check(fstat(a,&st)==0&&(st.st_mode&07777)==04777,"a chmod after WRITE retains its newly set privilege bit");
	close(done[0]);close(begun[0]);
out:
	if(a>=0)close(a);
	if(b>=0)close(b);
	stop(&p);
}
struct enumeration_dirent{
	uint64_t ino,off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

static void enumeration_without_lookup(void){
	peer p=start(true,false,0,16);
	check(p.pid>0,"start large directory peer");if(p.pid<0)return;
	int fd=open(TARGET,O_RDONLY|O_DIRECTORY);
	check(fd>=0,"open large directory");
	peer_stats before=snapshot(&p);
	char*buffer=malloc(4096);
	unsigned count=0;bool valid=fd>=0&&buffer,metadata=true;ssize_t length=0;
	while(valid&&(length=getdents64(fd,buffer,4096))>0){
		for(size_t offset=0;offset<(size_t)length;){
			struct enumeration_dirent*entry=(void*)(buffer+offset);
			char name[16];snprintf(name,sizeof(name),"entry-%04u",count);
			if((size_t)length-offset<offsetof(struct enumeration_dirent,name)+1||
				entry->reclen<offsetof(struct enumeration_dirent,name)+1||
				entry->reclen>(size_t)length-offset||
				!memchr(entry->name,0,entry->reclen- offsetof(struct enumeration_dirent,name))){valid=false;break;}
			if(strcmp(entry->name,name)||entry->ino!=count+100||entry->type!=8)metadata=false;
			count++;offset+=entry->reclen;
		}
	}
	check(valid&&metadata&&length==0&&count==5000,"getdents returns 5000 directory names, inode numbers and types");
	peer_stats after=snapshot(&p);
	check(after.lookups==before.lookups,"getdents does not look up directory children");
	free(buffer);
	if(fd>=0)close(fd);
	stop(&p);
}

static void stat_interrupt(void){
	peer p=start(true,false,0,3);check(p.pid>0,"start interruptible stat peer");if(p.pid<0)return;
	int fd=open(TARGET "/file",O_RDWR);if(fd>=0&&fchown(fd,0,0))fd=-1;
	check(fd>=0,"prepare a writable file for a blocked stat");
	if(fd<0){stop(&p);return;}
	command(&p,'w');check(event(&p,'A'),"hold WRITE before interrupting stat");
	int ready[2];
	if(pipe(ready)){check(false,"prepare an interruptible stat barrier");close(fd);stop(&p);return;}
	pid_t writer=fork();
	if(!writer)_exit(write(fd,"x",1)==1?0:2);
	check(event(&p,'H'),"writer reaches the daemon with the inode busy");
	pid_t statter=fork();
	if(!statter){
		close(ready[0]);handler();(void)write(ready[1],"R",1);
		struct stat st;int r=fstat(fd,&st);_exit(r<0&&errno==EINTR?0:2);
	}
	close(ready[1]);char barrier=0;
	check(read(ready[0],&barrier,1)==1&&barrier=='R',"interruptible stat waiter installs its handler");
	check(interrupted(statter),"stat behind WRITE returns EINTR instead of sleeping uninterruptibly");
	command(&p,'p');check(child_ok(writer),"the held WRITE still completes after its stat waiter returns");
	close(ready[0]);close(fd);stop(&p);
}
// the position is another's while its WRITE is held: a signal does not end the wait for it
static void position_interrupt(void){
	peer p=start(true,false,0,3);check(p.pid>0,"start a peer that holds the position of a file");if(p.pid<0)return;
	int fd=open(TARGET "/file",O_RDWR);
	command(&p,'w');check(event(&p,'A'),"hold WRITE before interrupting lseek");
	pid_t writer=fork();
	if(!writer)_exit(write(fd,"x",1)==1?0:2);
	check(event(&p,'H'),"writer reaches the daemon with the position");
	restart_shared*shared=restart_shared_new();
	if(!shared){check(false,"map the memory shared with the interrupted process");_exit(1);}
	pid_t seeker=fork();
	if(!seeker){
		restart_catch(shared,SIGUSR1,0);shared->ready=1;
		_exit(lseek(fd,5,SEEK_SET)==5?0:2);
	}
	bool waits=seeker>0&&restart_reaches(&shared->ready,1);
	test_wait_while(waits&&restart_state(seeker)=='R')usleep(1000);
	waits=waits&&restart_state(seeker)=='D';
	if(seeker>0)kill(seeker,SIGUSR1);
	// long enough for one that is interrupted to have gone
	usleep(100000);
	check(waits&&restart_state(seeker)=='D'&&!shared->handled,"lseek behind WRITE waits on through a signal");
	command(&p,'p');check(child_ok(writer),"the held WRITE completes after the signal to lseek");
	check(child_ok(seeker)&&shared->handled==1,"lseek succeeds after WRITE, and the handler has run");
	munmap(shared,sizeof(*shared));close(fd);stop(&p);
}
void test_fuse_regressions(void){
	signal(SIGPIPE,SIG_IGN);
	pid_t unit=fork();
	if(!unit){char*argv[]={"fuse-api-test",NULL};execv("/usr/bin/fuse-api-test",argv);_exit(104);}
	check(child_ok(unit),"native library fault injection restores backing fds and node references");
	mkdir(TARGET,0755);initialization();identity(false);identity(true);permissions();open_permissions();
	delayed(FUSE_WRITE,1);delayed(FUSE_OPEN,2);delayed(FUSE_CREATE,1);
	ignored_signal();unsent_signal(false);unsent_signal(true);
	flush_interrupt();unsent_flush();release_background();attribute_aliases();
	write_privileges();dynamic_flags();mappings();malformed_replies();
	writer_serialization();stat_interrupt();position_interrupt();enumeration_without_lookup();unmount_without_destroy();rmdir(TARGET);
}
