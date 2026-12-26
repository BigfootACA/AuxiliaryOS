/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A rename which waits for a FUSE server keeps only its own paths waiting: the
 * server may rename elsewhere to answer, or never answer at all.
 */
#define FUSE_USE_VERSION 31
#include<tests/wait.h>
#include<fuse3/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>
#include<sys/pidfd.h>
#include<sys/stat.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define ROOT   "/tmp/mount-lock"
#define MNT    ROOT "/fuse"
#define BACK   ROOT "/back"
#define LOCAL  ROOT "/local"
#define SPARE  ROOT "/spare"
/* Only ends a wait which would have none of its own. */
#define GUARD_MS 20000

static bool stuck;
static int entered=-1,never=-1;

static int peer_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	(void)fi;
	memset(st,0,sizeof(*st));
	if(!strcmp(path,"/")||!strcmp(path,"/dir"))st->st_mode=S_IFDIR|0755,st->st_nlink=2;
	else if(!strcmp(path,"/a"))st->st_mode=S_IFREG|0644,st->st_nlink=1;
	else return -ENOENT;
	return 0;
}
static int peer_rename(const char*from,const char*to,unsigned flags){
	char byte;
	(void)from,(void)to,(void)flags;
	if(!stuck)return rename(BACK "/x",BACK "/y")?-errno:0;
	(void)write(entered,"r",1);
	(void)read(never,&byte,1);
	return -EIO;
}
static const struct fuse_operations peer_operations={.getattr=peer_getattr,.rename=peer_rename};

typedef struct peer{
	pid_t pid;
	int entered,never;
}peer;

static bool peer_start(peer*p,bool holds){
	int ready[2],note[2],hold[2];
	char byte;
	if(pipe(ready)||pipe(note)||pipe(hold))return false;
	if(!(p->pid=fork())){
		struct fuse_args args=FUSE_ARGS_INIT(0,NULL);
		stuck=holds,entered=note[1],never=hold[0];
		struct fuse*f=fuse_new(&args,&peer_operations,sizeof(peer_operations),NULL);
		close(hold[1]);
		if(!f||fuse_mount(f,MNT)||write(ready[1],"m",1)!=1)_exit(1);
		(void)fuse_loop(f);
		_exit(0);
	}
	close(ready[1]);close(note[1]);close(hold[0]);
	const bool mounted=p->pid>0&&read(ready[0],&byte,1)==1;
	close(ready[0]);
	p->entered=note[0],p->never=hold[1];
	return mounted;
}

/* Whether child ended with status 0 before the guard; one which did not is killed. */
static bool ends(pid_t child,int*result){
	int status=0;
	struct pollfd ended={.fd=child>0?pidfd_open(child,0):-1,.events=POLLIN};
	const bool done=ended.fd>=0&&poll(&ended,1,GUARD_MS)==1;
	if(ended.fd>=0)close(ended.fd);
	if(child<=0)return false;
	if(!done)(void)kill(child,SIGKILL);
	// one stuck in the kernel is left behind rather than waited for
	if(waitpid(child,&status,done?0:WNOHANG)!=child)return false;
	if(result)*result=status;
	return done&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

/* Renames in the mount; its exit status is the errno. */
static pid_t renamer(void){
	const pid_t child=fork();
	if(!child)_exit(rename(MNT "/a",MNT "/b")?errno:0);
	return child;
}

static bool touch(const char*path){
	const int fd=open(path,O_WRONLY|O_CREAT|O_CLOEXEC,0600);
	if(fd<0)return false;
	close(fd);
	return true;
}

/* What has nothing to do with the server: a rename, a mount and an unmount. */
static bool others_work(void){
	const pid_t child=fork();
	if(!child){
		if(!touch(LOCAL "/one")||rename(LOCAL "/one",LOCAL "/two")||rename(LOCAL "/two",LOCAL "/one"))_exit(1);
		if(mount("tmpfs",SPARE,"tmpfs",0,"size=64k"))_exit(2);
		if(!touch(SPARE "/s")||rename(SPARE "/s",SPARE "/t")||unlink(SPARE "/t"))_exit(3);
		_exit(umount(SPARE)?4:0);
	}
	return ends(child,NULL);
}

static void backing_case(void){
	peer p;
	if(!peer_start(&p,false)){check(false,"mount a server which renames while it renames");return;}
	check(touch(BACK "/x"),"a file for the server to rename");
	check(ends(renamer(),NULL),"a server renames below a rename it serves");
	check(access(BACK "/y",F_OK)==0,"and did rename");
	check(!umount(MNT),"unmount it");
	check(ends(p.pid,NULL),"the server leaves");
	close(p.entered);close(p.never);
	unlink(BACK "/y");
}

/* A lazy unmount waits for the rename, and with force cuts the connection first. */
static void detach_case(bool force){
	peer p;
	char byte;
	int status=0;
	if(!peer_start(&p,true)){check(false,"mount a server which never answers a rename");return;}
	const pid_t child=renamer();
	check(child>0&&read(p.entered,&byte,1)==1,"the server has the rename");
	const pid_t lazy=fork();
	if(!lazy)_exit(umount2(MNT,MNT_DETACH|(force?MNT_FORCE:0))?errno:0);
	if(force)check(ends(lazy,NULL),"a forced lazy unmount cuts the connection and detaches");
	else{
		check(others_work(),"renames and mounts elsewhere go on meanwhile");
		struct pollfd waiting={.fd=lazy>0?pidfd_open(lazy,0):-1,.events=POLLIN};
		check(waiting.fd>=0&&!poll(&waiting,1,0),"a lazy unmount waits for the rename");
		if(waiting.fd>=0)close(waiting.fd);
		check(!kill(p.pid,SIGKILL),"kill the server");
		check(ends(lazy,NULL),"and detaches once the rename is over");
	}
	(void)ends(child,&status);
	check(WIFEXITED(status)&&WEXITSTATUS(status),"the rename ends in an error");
	if(force)(void)kill(p.pid,SIGKILL);
	int gone=0;
	(void)ends(p.pid,&gone);
	check(umount(MNT)<0&&errno==EINVAL,"nothing is mounted there any more");
	close(p.entered);close(p.never);
}

static void stuck_case(bool force){
	peer p;
	char byte;
	int status=0;
	if(!peer_start(&p,true)){check(false,"mount a server which never answers a rename");return;}
	const pid_t child=renamer();
	check(child>0&&read(p.entered,&byte,1)==1,"the server has the rename");
	check(others_work(),"renames and mounts elsewhere do not wait for it");
	check(umount(MNT)<0&&errno==EBUSY,"unmounting what is being renamed in is busy");
	/* A mount over a folder above waits, with nothing held, and can be killed. */
	const pid_t over=fork();
	if(!over)_exit(mount("tmpfs",ROOT,"tmpfs",0,"size=64k")?1:0);
	if(over>0){
		(void)kill(over,SIGKILL);
		int killed=0;
		(void)ends(over,&killed);
		check(WIFSIGNALED(killed)&&WTERMSIG(killed)==SIGKILL,"a mount waiting for the rename can be killed");
	}
	check(others_work(),"and leaves nothing held behind");
	if(force){
		const pid_t forced=fork();
		if(!forced){
			(void)umount2(MNT,MNT_FORCE);
			_exit(0);
		}
		check(ends(forced,NULL),"a forced unmount cuts the connection");
	}else check(!kill(p.pid,SIGKILL),"kill the server");
	(void)ends(child,&status);
	check(WIFEXITED(status)&&WEXITSTATUS(status),"the rename ends in an error");
	if(force)(void)kill(p.pid,SIGKILL);
	int gone=0;
	(void)ends(p.pid,&gone);
	// a forced unmount may have met the renamer's last references
	check(!umount(MNT)||errno==EINVAL,"the mount can be taken down");
	close(p.entered);close(p.never);
}

/* Several processors rename on two file systems and devtmpfs, while another mounts. */
static void stress_case(void){
	static const char*const dirs[]={LOCAL,BACK,"/dev/mount-lock"};
	pid_t children[4]={0};
	bool good=true;
	if(mkdir(dirs[2],0700)&&errno!=EEXIST){check(false,"a folder in devtmpfs");return;}
	for(size_t i=0;i<4;i++){
		if((children[i]=fork()))continue;
		if(i==3){
			for(unsigned n=0;n<200;n++)
				if(mount("tmpfs",SPARE,"tmpfs",0,"size=64k")||umount(SPARE))_exit(1);
			_exit(0);
		}
		char a[64],b[64];
		snprintf(a,sizeof(a),"%s/sa",dirs[i]);
		snprintf(b,sizeof(b),"%s/sb",dirs[i]);
		if(mkdir(a,0700))_exit(2);
		for(unsigned n=0;n<400;n++)
			if(rename(a,b)||rename(b,a))_exit(3);
		_exit(rmdir(a)?4:0);
	}
	for(size_t i=0;i<4;i++)good=ends(children[i],NULL)&&good;
	check(good,"renames on tmpfs and devtmpfs run beside mounts and unmounts");
	(void)rmdir(dirs[2]);
}

void test_mount_lock(void){
	mkdir(ROOT,0755);mkdir(MNT,0755);mkdir(BACK,0755);mkdir(LOCAL,0755);mkdir(SPARE,0755);
	// the backing and the local folder are file systems apart from the server's
	check(!mount("tmpfs",BACK,"tmpfs",0,"size=1m")&&!mount("tmpfs",LOCAL,"tmpfs",0,"size=1m"),
		"two file systems to rename on");
	stress_case();
	backing_case();
	stuck_case(false);
	stuck_case(true);
	detach_case(false);
	detach_case(true);
	(void)umount(LOCAL);(void)umount(BACK);
	rmdir(MNT);rmdir(BACK);rmdir(LOCAL);rmdir(SPARE);rmdir(ROOT);
}
