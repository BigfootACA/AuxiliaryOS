/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define main passthrough_main
#include"../libfuse/passthrough.c"
#undef main
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<sys/mount.h>
#include<sys/wait.h>
#include<ipcbus.h>
extern void ktest_check(bool ok,const char*what);
#define check ktest_check
#define REVIEW "/tmp/fuse-review"
#define BACKING "/tmp/fuse-review-backing"
typedef struct review_counts{unsigned dirs,syncs,releases,accesses,bad;}review_counts;
static review_counts counts;
static uint64_t directory_fh[2];
static int events,gate,policy;
static bool gated;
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
static void change_gate(void){
	if(gated)return;
	gated=true;write(events,"C",1);char c;read(gate,&c,1);
}
static int review_chmod(const char*path,mode_t mode,struct fuse_file_info*fi){
	change_gate();return pass_chmod(path,mode,fi);
}
static int review_chown(const char*path,uid_t uid,gid_t gid,struct fuse_file_info*fi){
	change_gate();return pass_chown(path,uid,gid,fi);
}
static int review_opendir(const char*path,struct fuse_file_info*fi){
	counts.dirs++;if(policy==1)return -EACCES;
	int r=pass_opendir(path,fi);
	if(!r&&counts.dirs<=2)directory_fh[counts.dirs-1]=fi->fh;
	if(!r&&counts.dirs==2&&directory_fh[0]==directory_fh[1])counts.bad++;
	return r;
}
static int review_syncdir(const char*path,int data,struct fuse_file_info*fi){
	counts.syncs++;if(pass_fsync(path,data,fi))counts.bad++;
	if(counts.syncs<=2&&fi->fh!=directory_fh[counts.syncs-1])counts.bad++;
	return -EIO;
}
static int review_releasedir(const char*path,struct fuse_file_info*fi){
	counts.releases++;
	if(counts.releases<=2&&fi->fh!=directory_fh[counts.releases-1])counts.bad++;
	return pass_releasedir(path,fi);
}
static int review_access(const char*path,int mask){
	(void)path;counts.accesses++;if(mask!=X_OK)counts.bad++;
	return policy==2?-EACCES:policy==3?-ENOSYS:0;
}
static void*review_init(struct fuse_conn_info*conn,struct fuse_config*cfg){
	(void)conn;cfg->attr_timeout=0;write(events,"I",1);return BACKING;
}
static void review_destroy(void*data){(void)data;write(events,&counts,sizeof(counts));}
static bool pending(int fd,int ms){struct pollfd p={.fd=fd,.events=POLLIN};return poll(&p,1,ms)==1&&(p.revents&POLLIN);}
static bool notice(int fd,char expected){char c=0;return pending(fd,-1)&&read(fd,&c,1)==1&&c==expected;}
typedef struct review_peer{pid_t pid;int event,command;}review_peer;
static review_peer review_start(int kind){
	int notify[2],command[2];review_peer p={.pid=-1};
	if(pipe(notify)||pipe(command))return p;
	p.pid=fork();
	if(!p.pid){
		close(notify[0]);close(command[1]);events=notify[1];gate=command[0];policy=kind;gated=false;
		counts=(review_counts){0};struct fuse_operations op=pass_ops;
		op.init=review_init;op.destroy=review_destroy;op.chmod=review_chmod;op.chown=review_chown;
		op.opendir=review_opendir;op.fsyncdir=review_syncdir;op.releasedir=review_releasedir;op.access=review_access;
		char*argv[]={"test","-oallow_other,default_permissions",NULL};
		struct fuse_args args=FUSE_ARGS_INIT(kind==5?2:0,argv);
		struct fuse*f=fuse_new(&args,&op,sizeof(op),BACKING);
		if(!f||fuse_mount(f,REVIEW))_exit(111);
		write(events,"R",1);int r=fuse_loop(f);fuse_destroy(f);_exit(r?112:0);
	}
	close(notify[1]);close(command[0]);p.event=notify[0];p.command=command[1];
	check(p.pid>0&&notice(p.event,'R')&&notice(p.event,'I'),"start actual passthrough review daemon");
	return p;
}
static review_counts review_stop(review_peer*p){
	review_counts out={0};int status=0;
	check(umount(REVIEW)==0,"unmount passthrough review filesystem");
	check(pending(p->event,-1)&&read(p->event,&out,sizeof(out))==sizeof(out),"read callback lifecycle counters");
	check(waitpid(p->pid,&status,0)==p->pid&&WIFEXITED(status)&&!WEXITSTATUS(status),"review daemon terminates normally");
	close(p->event);close(p->command);return out;
}
static void abort_review(void){
	(void)abort_ipcbus_connection();
}
static bool joined(pid_t pid){int status=0;return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);}
static void permission_reentry(void){
	review_peer p=review_start(0);int result[2],local[2];pipe(result);pipe(local);
	pid_t client=fork();
	if(!client){
		close(result[0]);int fd=open(REVIEW "/file",O_RDWR);struct stat st;
		bool ok=fd>=0&&chmod(REVIEW "/file",0640)==0&&fchmod(fd,0600)==0&&
			chown(REVIEW "/file",0,0)==0&&fchown(fd,0,0)==0&&fstat(fd,&st)==0&&(st.st_mode&0777)==0600;
		if(fd>=0)close(fd);
		write(result[1],ok?"Y":"N",1);_exit(ok?0:1);
	}
	close(result[1]);check(notice(p.event,'C'),"passthrough receives chmod while client waits in permission change");
	pid_t other=fork();
	if(!other){close(local[0]);bool ok=chmod(BACKING "/other",0600)==0;write(local[1],ok?"Y":"N",1);_exit(ok?0:1);}
	close(local[1]);bool independent=notice(local[0],'Y');
	check(independent,"an unrelated local inode changes mode while remote chmod is pending");
	write(p.command,"G",1);bool completed=notice(result[0],'Y');
	check(completed,"passthrough chmod fchmod chown and fchown reenter the local backend without deadlock");
	if(!completed)abort_review();
	check(joined(client),"join permission client after bounded completion or abort");check(joined(other),"join independent local permission client");
	if(completed)review_stop(&p);
	else{kill(p.pid,SIGKILL);waitpid(p.pid,NULL,0);umount(REVIEW);close(p.event);close(p.command);}
	close(result[0]);close(local[0]);
}
static void directory_handles(void){
	review_peer p=review_start(0);int a=open(REVIEW,O_RDONLY|O_DIRECTORY);
	int b=a<0?-1:openat(a,".",O_RDONLY|O_DIRECTORY);
	check(a>=0&&b>=0,"open independent mount-root directory descriptions");
	check(a>=0&&fsync(a)<0&&errno==EIO,"fsync immediately after root open reaches FSYNCDIR and returns daemon error");
	check(b>=0&&fsync(b)<0&&errno==EIO,"dot root open owns a second directory fh");
	if(a>=0)close(a);
	if(b>=0)close(b);
	struct statfs st;check(statfs(REVIEW,&st)==0,"background directory releases finish before unmount");
	review_counts out=review_stop(&p);
	check(out.dirs==2,"root opens exactly two directory handles");
	check(out.syncs==2,"both directory handles receive FSYNCDIR");
	check(out.releases==2,"both directory handles receive RELEASEDIR");
	check(!out.bad,"directory handle callbacks retain matching daemon state");
	p=review_start(1);a=open(REVIEW,O_RDONLY|O_DIRECTORY);
	check(a<0&&errno==EACCES,"root open reports OPENDIR rejection before getdents");if(a>=0)close(a);
	out=review_stop(&p);check(out.dirs==1&&!out.releases,"failed OPENDIR pins no mount-table or descriptor handle");
}
static void chdir_access(void){
	for(int mode=2;mode<=5;mode++){
		review_peer p=review_start(mode);unsigned attempts=mode==3?2:1;
		for(unsigned i=0;i<attempts;i++){
			int r=chdir(REVIEW);
			check(mode==2?(r<0&&errno==EACCES):r==0,"chdir honors daemon denial allow ENOSYS and default permissions");
			if(!r)chdir("/");
		}
		if(mode==5){
			chmod(BACKING,0700);pid_t other=fork();
			if(!other){
				if(setgid(1001)||setuid(1001))_exit(1);
				_exit(chdir(REVIEW)<0&&errno==EACCES?0:2);
			}
			check(joined(other),"default_permissions denies chdir from inode mode without daemon ACCESS");chmod(BACKING,0755);
		}
		int fd=open(REVIEW "/file",O_RDONLY);check(fd>=0,"ordinary traversal does not query daemon ACCESS");if(fd>=0)close(fd);
		review_counts out=review_stop(&p);
		check(out.accesses==(mode==5?0U:1U)&&!out.bad,"only explicit chdir queries ACCESS X_OK and ENOSYS is cached");
	}
}
void test_fuse_review(void){
	mkdir(REVIEW,0755);mkdir(BACKING,0755);
	int fd=open(BACKING "/file",O_CREAT|O_RDWR,0644);if(fd>=0)close(fd);
	fd=open(BACKING "/other",O_CREAT|O_RDWR,0644);if(fd>=0)close(fd);
	permission_reentry();directory_handles();chdir_access();
	unlink(BACKING "/file");unlink(BACKING "/other");rmdir(BACKING);rmdir(REVIEW);
}
