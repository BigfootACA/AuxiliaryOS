/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define FUSE_USE_VERSION 31
#include<tests/wait.h>
#include<fuse3/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<sys/statfs.h>
#include<sys/wait.h>
#include<syscall.h>
#include<ipcbus.h>

extern void ktest_check(bool ok,const char*what);
extern const struct fuse_operations fuse_hello_ops;
#define check ktest_check
#define MOUNT "/tmp/fuse-test"

typedef struct test_node{char path[128];mode_t mode;size_t size;char data[16384];}test_node;
static test_node nodes[8];
static int notify_fd;
typedef struct fuse_audit{unsigned opens,dirs,flushes,syncs,datasyncs,releases,releasedirs,live,bad,noatime_opens;}fuse_audit;
static fuse_audit audit;
static bool handles[128];
static bool wrote[128],flushed[128];
static unsigned next_handle;
static uint64_t lookups;

static bool abort_ipcbus_connection(void){
	static const char prefix[]="/kernel/fs/fuse/";
	ipcbus_result listing={0},reply={0};
	int bus=ipcbus_create();
	bool done=false;
	if(bus<0)return false;
	if(ipcbus_list(bus,"/kernel/fs/fuse",&listing)<0)goto out;
	if(listing.status<0){ipcbus_result_release(bus,&listing);goto out;}
	for(size_t i=0;i<ipcbus_view_count(listing.value);i++){
		ipcbus_view row=ipcbus_view_at(listing.value,i);
		const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		if(!path||strncmp(path,prefix,sizeof(prefix)-1)||!path[sizeof(prefix)-1])continue;
		if(ipcbus_call_method(bus,path,"Abort",NULL,&reply)>=0&&reply.status>=0)
			done=true;
		ipcbus_result_release(bus,&reply);
		if(done)break;
	}
	ipcbus_result_release(bus,&listing);
out:
	ipcbus_destroy(bus);
	return done;
}

static int audit_open(const char*path,struct fuse_file_info*fi){
	(void)path;
	if(fi->flags&O_NOATIME)audit.noatime_opens++;
	if(++next_handle>=128)return -EMFILE;
	fi->fh=next_handle;handles[fi->fh]=true;audit.live++;audit.opens++;return 0;
}
static bool audit_handle(struct fuse_file_info*fi){
	bool valid=fi&&fi->fh<128&&handles[fi->fh];
	if(!valid)audit.bad++;
	return valid;
}
static int audit_opendir(const char*path,struct fuse_file_info*fi){
	int r=audit_open(path,fi);if(!r){audit.opens--;audit.dirs++;}return r;
}
static int audit_flush(const char*path,struct fuse_file_info*fi){
	(void)path;if(audit_handle(fi))flushed[fi->fh]=true;audit.flushes++;return 0;
}
static int audit_sync(const char*path,int data,struct fuse_file_info*fi){
	(void)path;
	if(audit_handle(fi)&&!wrote[fi->fh])audit.bad++;
	if(data)audit.datasyncs++;
	audit.syncs++;return 0;
}
static int audit_release(const char*path,struct fuse_file_info*fi){
	(void)path;
	if(audit_handle(fi)){
		if(wrote[fi->fh]&&!flushed[fi->fh])audit.bad++;
		handles[fi->fh]=false;audit.live--;
	}
	audit.releases++;return 0;
}
static int audit_releasedir(const char*path,struct fuse_file_info*fi){
	int r=audit_release(path,fi);audit.releases--;audit.releasedirs++;return r;
}
static void audit_destroy(void*data){(void)data;(void)write(notify_fd,&audit,sizeof(audit));}

static test_node*node(const char*path){
	for(unsigned i=0;i<8;i++)if(nodes[i].mode&&!strcmp(nodes[i].path,path))return &nodes[i];
	return NULL;
}
static int test_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	test_node*n=node(path);
	(void)fi;memset(st,0,sizeof(*st));
	if(!strcmp(path,"/")){st->st_mode=S_IFDIR|0755;st->st_nlink=2;return 0;}
	if(!n)return -ENOENT;
	st->st_mode=n->mode;st->st_nlink=1;st->st_size=n->size;
	return 0;
}
static int test_create(const char*path,mode_t mode,struct fuse_file_info*fi){
	if(node(path))return -EEXIST;
	for(unsigned i=0;i<8;i++)if(!nodes[i].mode){
		snprintf(nodes[i].path,sizeof(nodes[i].path),"%s",path);
		nodes[i].mode=(mode&S_IFMT)?mode:S_IFREG|mode;nodes[i].size=0;
		return fi?audit_open(path,fi):0;
	}
	return -ENOSPC;
}
static int test_mkdir(const char*path,mode_t mode){return test_create(path,S_IFDIR|mode,NULL);}
static int test_read(const char*path,char*buf,size_t size,off_t off,struct fuse_file_info*fi){
	test_node*n=node(path);
	(void)fi;
	if(!n)return -ENOENT;
	if(off<0)return -EINVAL;
	if((size_t)off>=n->size)return 0;
	if(size>n->size-off)size=n->size-off;
	memcpy(buf,n->data+off,size);return size;
}
static int test_readlink(const char*path,char*buf,size_t size){
	test_node*n=node(path);
	if(!n||!(n->mode&S_IFLNK))return -ENOENT;
	if(size>n->size)size=n->size;
	memcpy(buf,n->data,size);
	return 0;
}
static int test_write(const char*path,const char*buf,size_t size,off_t off,struct fuse_file_info*fi){
	test_node*n=node(path);
	if(audit_handle(fi))wrote[fi->fh]=true;
	if(!n)return -ENOENT;
	if(off<0||(size_t)off>sizeof(n->data)||size>sizeof(n->data)-off)return -ENOSPC;
	memcpy(n->data+off,buf,size);if((size_t)off+size>n->size)n->size=off+size;
	return size;
}
static int test_truncate(const char*path,off_t size,struct fuse_file_info*fi){
	test_node*n=node(path);
	(void)fi;
	if(!n)return -ENOENT;
	if(size<0||(size_t)size>sizeof(n->data))return -ENOSPC;
	if((size_t)size>n->size)memset(n->data+n->size,0,size-n->size);
	n->size=size;return 0;
}
static int test_chmod(const char*path,mode_t mode,struct fuse_file_info*fi){
	test_node*n=node(path);
	(void)fi;if(!n)return -ENOENT;
	n->mode=(n->mode&S_IFMT)|(mode&07777);return 0;
}
static int test_unlink(const char*path){test_node*n=node(path);if(!n)return -ENOENT;n->mode=0;return 0;}
static int test_rename(const char*from,const char*to,unsigned flags){
	test_node*n=node(from);
	if(flags)return -EINVAL;
	if(!n)return -ENOENT;
	snprintf(n->path,sizeof(n->path),"%s",to);return 0;
}
static int test_readdir(const char*path,void*buf,fuse_fill_dir_t fill,off_t off,
	struct fuse_file_info*fi,enum fuse_readdir_flags flags
){
	(void)off;(void)fi;(void)flags;
	fill(buf,".",NULL,0,0);fill(buf,"..",NULL,0,0);
	for(unsigned i=0;i<8;i++){
		const char*name=strrchr(nodes[i].path,'/');
		size_t length=name?(size_t)(name-nodes[i].path):0;
		if(!nodes[i].mode||!name)continue;
		if((!strcmp(path,"/")&&!length)||(strlen(path)==length&&!memcmp(nodes[i].path,path,length)))
			if(fill(buf,name+1,NULL,0,0))break;
	}
	return 0;
}
static void*test_init(struct fuse_conn_info*conn,struct fuse_config*cfg){
	(void)conn;cfg->attr_timeout=0;cfg->entry_timeout=0;return NULL;
}
static const struct fuse_operations test_ops={.init=test_init,.getattr=test_getattr,
	.create=test_create,.mkdir=test_mkdir,.read=test_read,.write=test_write,.truncate=test_truncate,
	.chmod=test_chmod,.unlink=test_unlink,.rmdir=test_unlink,.rename=test_rename,.readdir=test_readdir,
	.readlink=test_readlink,
	.open=audit_open,.opendir=audit_opendir,.flush=audit_flush,.fsync=audit_sync,
	.release=audit_release,.releasedir=audit_releasedir,.destroy=audit_destroy};

static bool event_value(int fd,char expected){
	struct pollfd pollfd={.fd=fd,.events=POLLIN};
	char value;
	return test_wait_poll(&pollfd,1,-1)==1&&read(fd,&value,1)==1&&(!expected||value==expected);
}
static bool event(int fd){return event_value(fd,0);}
static bool event_text(int fd,char*value,size_t size){
	struct pollfd pollfd={.fd=fd,.events=POLLIN};
	ssize_t length;
	if(test_wait_poll(&pollfd,1,-1)!=1||(length=read(fd,value,size-1))<=0)return false;
	value[length]=0;
	return true;
}

static void low_getattr(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){
	struct stat st={.st_ino=ino,.st_mode=ino==1?S_IFDIR|0755:S_IFREG|0644,.st_size=4096,.st_nlink=1};
	(void)fi;fuse_reply_attr(req,&st,0);
}
static void low_lookup(fuse_req_t req,fuse_ino_t ino,const char*name){
	struct fuse_entry_param entry={.ino=2,.attr={.st_ino=2,.st_mode=S_IFREG|0644,.st_size=4096,.st_nlink=1}};
	(void)ino;
	if(strcmp(name,"hold"))fuse_reply_err(req,ENOENT);else fuse_reply_entry(req,&entry);
	if(!strcmp(name,"hold"))lookups++;
}
static void low_interrupt(fuse_req_t req,void*data){
	(void)data;(void)write(notify_fd,"I",1);fuse_reply_err(req,EINTR);
}
static void low_read(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi){
	(void)req;(void)ino;(void)size;(void)off;(void)fi;
	(void)write(notify_fd,"P",1);
	fuse_req_interrupt_func(req,low_interrupt,NULL);
}
static void low_init(void*data,struct fuse_conn_info*conn){(void)data;conn->want|=FUSE_CAP_READDIRPLUS;}
static void low_readdirplus(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi){
	char buffer[512];
	struct fuse_entry_param entry={.ino=2,.attr={.st_ino=2,.st_mode=S_IFREG|0644,.st_nlink=1,.st_size=4096}};
	(void)ino;(void)fi;
	size_t needed=fuse_add_direntry_plus(req,buffer,sizeof(buffer),"hold",&entry,1);
	if(!off&&size>=needed)lookups++;
	fuse_reply_buf(req,buffer,!off&&size>=needed?needed:0);
}
static void low_forget(fuse_req_t req,fuse_ino_t ino,uint64_t count){
	(void)ino;
	bool valid=count<=lookups;if(valid)lookups-=count;
	(void)write(notify_fd,valid&&lookups==0?"F":"B",1);fuse_reply_none(req);
}
static const struct fuse_lowlevel_ops low_ops={.init=low_init,.getattr=low_getattr,
	.lookup=low_lookup,.read=low_read,.readdirplus=low_readdirplus,.forget=low_forget};

static pid_t start_daemon(unsigned kind,int*notify){
	int ready[2],pending[2];
	pid_t pid;
	if(pipe(ready)||pipe(pending))return -1;
	pid=fork();
	if(!pid){
		struct fuse_args args=FUSE_ARGS_INIT(0,NULL);
		char*options[]={"fuse-hello","-oro,attr_timeout=0,kernel_cache",NULL};
		char*allow_other[]={"fuse-test","-oallow_other",NULL};
		if(kind==3){args.argc=2;args.argv=options;}
		else if(kind==0){args.argc=2;args.argv=allow_other;}
		struct fuse_session*se;
		struct fuse*f=NULL;
		close(ready[0]);close(pending[0]);notify_fd=pending[1];
		if(kind==1)se=fuse_session_new(&args,&low_ops,sizeof(low_ops),NULL);
		else{
			const struct fuse_operations*ops=kind>=2?&fuse_hello_ops:&test_ops;
			f=fuse_new(&args,ops,sizeof(*ops),NULL);se=f?fuse_get_session(f):NULL;
		}
		if(!se||fuse_session_mount(se,MOUNT)<0)_exit(90);
		write(ready[1],"R",1);close(ready[1]);
		int r=fuse_session_loop(se);
		if(f)fuse_destroy(f);else fuse_session_destroy(se);
		_exit(r?91:0);
	}
	close(ready[1]);close(pending[1]);
	bool ready_ok=pid>0&&event(ready[0]);close(ready[0]);
	if(!ready_ok){if(pid>0){kill(pid,SIGKILL);waitpid(pid,NULL,0);}close(pending[0]);return -1;}
	*notify=pending[0];return pid;
}

static void high_test(void){
	int notify=-1,status=0,fd=-1;
	memset(nodes,0,sizeof(nodes));
	strlcpy(nodes[0].path,"/link",sizeof(nodes[0].path));
	nodes[0].mode=S_IFLNK|0777;
	nodes[0].size=4;
	memcpy(nodes[0].data,"motd",4);
	pid_t daemon=start_daemon(false,&notify);
	char*data=malloc(9000),*out=malloc(9000);
	struct stat st;
	struct statfs stats;
	check(daemon>0,"FUSE high-level daemon mounts before entering its request loop");
	if(daemon<0){free(data);free(out);return;}
	if(!data||!out){kill(daemon,SIGKILL);waitpid(daemon,NULL,0);close(notify);free(data);free(out);return;}
	for(size_t i=0;i<9000;i++)data[i]=(char)(i*37);
	check(mkdir(MOUNT "/dir",0750)==0,"FUSE MKDIR creates a directory");
	fd=open(MOUNT "/dir/file",O_CREAT|O_EXCL|O_RDWR,0640);
	check(fd>=0,"FUSE CREATE returns a handle and lookup attributes");
	if(fd>=0){
		check(write(fd,data,9000)==9000,"FUSE writes preserve a multi-page binary payload");
		check(pread(fd,out,9000,0)==9000&&!memcmp(data,out,9000),"FUSE READ replies survive record writev and syscall chunking");
		void*mapping=mmap(NULL,9000,PROT_READ,MAP_PRIVATE,fd,0);
		check(mapping!=MAP_FAILED&&!memcmp(mapping,data,9000),"FUSE private mappings read the complete binary payload");
		if(mapping!=MAP_FAILED)munmap(mapping,9000);
		mapping=mmap(NULL,9000,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
		check(mapping==MAP_FAILED&&errno==ENODEV,"FUSE shared writable mappings require writeback support");
		if(mapping!=MAP_FAILED)munmap(mapping,9000);
		check(fsync(fd)==0,"FUSE FSYNC completes");
		check(fdatasync(fd)==0,"FUSE FDATASYNC completes");
		check(syscall(84,(uintn_t)fd,0,128,2,0,0)==0,
			"sync_file_range completes without a filesystem sync");
		check(umount(MOUNT)==-1&&errno==EBUSY,"busy FUSE unmount returns EBUSY while a child is open");
		check(ftruncate(fd,123)==0&&fstat(fd,&st)==0&&st.st_size==123,"FUSE SETATTR truncates and GETATTR reports the new length");
		check(fchmod(fd,0600)==0&&fstat(fd,&st)==0&&(st.st_mode&0777)==0600,"FUSE SETATTR updates persistent mode bits");
		check(close(fd)==0,"FUSE FLUSH, RELEASE and FORGET complete on close");fd=-1;
	}
	fd=open(MOUNT "/dir/file",O_WRONLY|O_SYNC);
	check(fd>=0&&write(fd,"s",1)==1,"O_SYNC writes complete with filesystem sync");
	if(fd>=0)close(fd);
	fd=open(MOUNT "/dir/file",O_WRONLY|O_DSYNC);
	check(fd>=0&&write(fd,"d",1)==1,"O_DSYNC writes complete with data-only sync");
	if(fd>=0)close(fd);
	check(chmod(MOUNT "/dir",0755)==0&&chmod(MOUNT "/dir/file",0644)==0,
		"prepare FUSE noatime permission fixture");
	pid_t child=fork();
	if(child==0){
		if(setuid(1000)!=0)_exit(1);
		errno=0;
		int denied=open(MOUNT "/dir/file",O_RDONLY|O_NOATIME);
		if(denied>=0||errno!=EPERM)_exit(2);
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0,"FUSE O_NOATIME denies a non-owner");
	check(rename(MOUNT "/dir/file",MOUNT "/dir/renamed")==0,"FUSE RENAME moves a name");
	check(stat(MOUNT "/dir/file",&st)<0&&errno==ENOENT,"FUSE does not retain expired positive names");
	fd=open(MOUNT "/dir",O_RDONLY|O_DIRECTORY);
	if(fd>=0){
		char entries[1024];ssize_t size=getdents64(fd,entries,sizeof(entries));
		check(size>0&&memmem(entries,size,"renamed",7),"FUSE OPENDIR/READDIR returns the renamed entry");
		close(fd);
	}else check(false,"FUSE directory open succeeds");
	check(statfs(MOUNT,&stats)==0&&stats.f_type==0x65735546,"FUSE STATFS maps Linux statistics");
	{
		char tiny;
		check(readlink(MOUNT "/link",&tiny,1)==1&&tiny=='m',
			"FUSE readlink truncates to a short Linux userspace buffer");
	}
	check(unlink(MOUNT "/dir/renamed")==0&&rmdir(MOUNT "/dir")==0,"FUSE UNLINK and RMDIR remove entries");
	check(umount(MOUNT)==0,"idle FUSE unmount destroys the connection");
	fuse_audit observed={0};
	check(read(notify,&observed,sizeof(observed))==sizeof(observed)&&!observed.bad&&!observed.live&&
		observed.opens==observed.releases&&observed.dirs==observed.releasedirs&&
		observed.flushes>0&&observed.syncs==4&&observed.datasyncs==2&&
		observed.noatime_opens==0,
		"daemon observes balanced handles and distinct FSYNC/FDATASYNC callbacks");
	check(waitpid(daemon,&status,0)==daemon&&WIFEXITED(status)&&!WEXITSTATUS(status),"the high-level daemon exits after DESTROY");
	close(notify);free(data);free(out);
}

static void abort_test(bool explicit_abort){
	int notify=-1,result[2],status=0;
	pid_t daemon=start_daemon(true,&notify),reader;
	check(daemon>0,"start a low-level daemon for pending I/O");
	if(daemon<0)return;
	int dir=open(MOUNT,O_RDONLY|O_DIRECTORY);
	if(dir>=0){
		char entries[512];ssize_t used=getdents64(dir,entries,sizeof(entries));
		check(used>0&&memmem(entries,used,"hold",4),"FUSE READDIRPLUS decodes entries and balances lookup references");
		close(dir);
		check(event_value(notify,'F'),"the daemon receives an exactly balanced FORGET for READDIRPLUS");
	}else check(false,"open the low-level directory");
	if(pipe(result)){kill(daemon,SIGKILL);waitpid(daemon,NULL,0);close(notify);return;}
	reader=fork();
	if(!reader){
		close(result[0]);char byte,text[16];int error=0;
		int fd=open(MOUNT "/hold",O_RDONLY);
		if(fd<0)error=errno;
		else if(read(fd,&byte,1)>=0)error=ECONNRESET;
		else error=errno;
		if(fd>=0)close(fd);
		bool good=error==ENOTCONN||error==ECONNABORTED;
		int length=good?1:snprintf(text,sizeof(text),"%d",error);
		if(length>0)write(result[1],good?"D":text,length);
		_exit(good?0:92);
	}
	close(result[1]);
	check(reader>0&&event(notify),"observe the daemon receive READ before triggering abort");
	if(explicit_abort){
		check(abort_ipcbus_connection(),"the IPCBus connection abort method wakes pending callers");
	}
	char outcome[16]={0};
	bool completed=explicit_abort?event_text(result[0],outcome,sizeof(outcome)):false;
	kill(daemon,SIGKILL);waitpid(daemon,&status,0);
	if(!explicit_abort)completed=event_text(result[0],outcome,sizeof(outcome));
	check(completed&&!strcmp(outcome,"D"),explicit_abort?"explicit abort returns the waiting read":"daemon crash returns the waiting read");
	if(completed&&strcmp(outcome,"D"))printf("FUSE abort returned %s\n",outcome);
	if(reader>0)check(waitpid(reader,&status,0)==reader&&WIFEXITED(status)&&!WEXITSTATUS(status),"the pending client exits without a stuck kernel caller");
	check(umount(MOUNT)==0,"a disconnected FUSE mount remains removable");
	close(result[0]);close(notify);
}

static void interrupted(int signo){(void)signo;}
static void interrupt_test(void){
	int notify=-1,result[2],status=0;
	pid_t daemon=start_daemon(true,&notify),reader;
	check(daemon>0,"start a daemon for interruptible FUSE I/O");
	if(daemon<0)return;
	if(pipe(result)){kill(daemon,SIGKILL);waitpid(daemon,NULL,0);close(notify);return;}
	reader=fork();
	if(!reader){
		struct sigaction action={.sa_handler=interrupted};
		sigemptyset(&action.sa_mask);sigaction(SIGUSR1,&action,NULL);
		close(result[0]);int fd=open(MOUNT "/hold",O_RDONLY);char byte;
		int good=fd>=0&&read(fd,&byte,1)<0&&errno==EINTR;
		if(fd>=0)close(fd);
		if(good)write(result[1],"I",1);
		_exit(good?0:93);
	}
	close(result[1]);
	check(reader>0&&event(notify),"wait for the daemon to receive the interrupted request");
	if(reader>0)kill(reader,SIGUSR1);
	check(event_value(notify,'I'),"the daemon executes a registered interrupt callback");
	check(event(result[0]),"the caller returns EINTR after the daemon replies to its original request");
	if(reader>0)check(waitpid(reader,&status,0)==reader&&WIFEXITED(status)&&!WEXITSTATUS(status),"join the interrupted client");
	check(umount(MOUNT)==0,"unmount after a cancelled request and late interrupt");
	check(waitpid(daemon,&status,0)==daemon&&WIFEXITED(status)&&!WEXITSTATUS(status),"the daemon drains cancellation and DESTROY");
	close(result[0]);close(notify);
}

static void hello_test(void){
	int notify=-1,status=0;
	pid_t daemon=start_daemon(2,&notify);
	check(daemon>0,"mount the shipped hello example as a daemon");
	if(daemon<0)return;
	int fd=open(MOUNT "/hello",O_RDONLY);char text[64]={0};
	check(fd>=0&&read(fd,text,sizeof(text))==17&&!memcmp(text,"Hello from FUSE!\n",17),"read the shipped hello example through /dev/fuse");
	if(fd>=0)close(fd);
	pid_t other=fork();
	if(!other){
		if(setgid(1001)||setuid(1001))_exit(95);
		fd=open(MOUNT "/hello",O_RDONLY);_exit(fd<0&&errno==EACCES?0:96);
	}
	check(other>0&&waitpid(other,&status,0)==other&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a mount without allow_other rejects another uid even for a world-readable file");
	check(umount(MOUNT)==0,"unmount the hello example");
	check(waitpid(daemon,&status,0)==daemon&&WIFEXITED(status)&&!WEXITSTATUS(status),"the hello example exits cleanly");
	close(notify);
}

static void mount_options_test(void){
	char options[256];
	int fd=open("/dev/fuse",O_RDWR|O_NONBLOCK);
	check(fd>=0,"open an independent FUSE descriptor for mount option validation");
	if(fd<0)return;
	snprintf(options,sizeof(options),"fd=%d,rootmode=40755,user_id=0",fd);
	check(mount("fuse",MOUNT,"fuse",0,options)<0&&errno==EINVAL,"reject incomplete Linux FUSE mount credentials");
	snprintf(options,sizeof(options),"fd=%d,rootmode=40755,user_id=0,group_id=0,max_read=0",fd);
	check(mount("fuse",MOUNT,"fuse",0,options)<0&&errno==EINVAL,"reject a zero FUSE max_read limit");
	snprintf(options,sizeof(options),"fd=%d,rootmode=40755,user_id=0,group_id=0,max_read=4096,allow_other,default_permissions",fd);
	check(mount("fuse",MOUNT,"fuse.test",0,options)==0,"accept a FUSE subtype and the Linux mount option set");
	pid_t helper=fork();int status=0;
	if(!helper){char*args[]={"fusermount3","-u",MOUNT,NULL};execv("/bin/fusermount3",args);_exit(97);}
	check(helper>0&&waitpid(helper,&status,0)==helper&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"the native mount helper unmounts a connection before INIT");
	close(fd);
}

static void readonly_test(void){
	int notify=-1,status=0;pid_t daemon=start_daemon(3,&notify);
	check(daemon>0,"mount a native daemon with ro, attr_timeout and kernel_cache options");
	if(daemon<0)return;
	int fd=open(MOUNT "/hello",O_RDONLY);check(fd>=0,"read-only native mount permits reading");
	if(fd>=0)close(fd);
	fd=open(MOUNT "/hello",O_WRONLY);
	check(fd<0&&errno==EROFS,"read-only mount rejects writes before a daemon OPEN can return EACCES");
	if(fd>=0)close(fd);
	check(umount(MOUNT)==0,"unmount the native read-only example");
	check(waitpid(daemon,&status,0)==daemon&&WIFEXITED(status)&&!WEXITSTATUS(status),"read-only example closes normally");
	close(notify);
}

void test_fuse(void){
	int fd;
	errno=0;
	fd=open("/sys/fs/fuse/connections",O_RDONLY);
	check(fd<0&&errno==ENOENT,"FUSE does not publish a private sysfs connections file");
	if(fd>=0)close(fd);
	errno=0;
	fd=open("/sys/fs/fuse/abort",O_RDONLY);
	check(fd<0&&errno==ENOENT,"FUSE does not publish a private sysfs abort file");
	if(fd>=0)close(fd);
	mkdir(MOUNT,0755);
	mount_options_test();hello_test();readonly_test();high_test();interrupt_test();abort_test(false);abort_test(true);
	extern void test_fuse_regressions(void);
	test_fuse_regressions();
	extern void test_fuse_review(void);
	test_fuse_review();
	rmdir(MOUNT);
}
