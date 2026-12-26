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
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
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
/* The server's mount in one namespace and another file system in a second. */
#define SAME   ROOT "/same"
/* Only ends a wait which would have none of its own. */
#define GUARD_MS 20000

static bool stuck,renamed;
static int entered=-1,never=-1;

static int peer_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	(void)fi;
	memset(st,0,sizeof(*st));
	if(!strcmp(path,"/")||!strcmp(path,renamed?"/d2":"/dir")||
		!strcmp(path,renamed?"/d2/inner":"/dir/inner"))st->st_mode=S_IFDIR|0755,st->st_nlink=2;
	else if(!strcmp(path,"/a"))st->st_mode=S_IFREG|0644,st->st_nlink=1;
	else return -ENOENT;
	return 0;
}
static int peer_rename(const char*from,const char*to,unsigned flags){
	char byte;
	(void)from,(void)to,(void)flags;
	if(!stuck)return rename(BACK "/x",BACK "/y")?-errno:0;
	(void)write(entered,"r",1);
	// a byte lets the rename go through
	if(read(never,&byte,1)!=1)return -EIO;
	renamed=true;
	return 0;
}
static const struct fuse_operations peer_operations={.getattr=peer_getattr,.rename=peer_rename};

typedef struct peer{
	pid_t pid;
	int entered,never;
}peer;

static bool peer_start_at(peer*p,bool holds,const char*at){
	int ready[2],note[2],hold[2];
	char byte;
	if(pipe(ready)||pipe(note)||pipe(hold))return false;
	if(!(p->pid=fork())){
		struct fuse_args args=FUSE_ARGS_INIT(0,NULL);
		stuck=holds,entered=note[1],never=hold[0];
		struct fuse*f=fuse_new(&args,&peer_operations,sizeof(peer_operations),NULL);
		close(hold[1]);
		if(!f||fuse_mount(f,at)||write(ready[1],"m",1)!=1)_exit(1);
		(void)fuse_loop(f);
		_exit(0);
	}
	close(ready[1]);close(note[1]);close(hold[0]);
	const bool mounted=p->pid>0&&read(ready[0],&byte,1)==1;
	close(ready[0]);
	p->entered=note[0],p->never=hold[1];
	return mounted;
}

static bool peer_start(peer*p,bool holds){
	return peer_start_at(p,holds,MNT);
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

/* A task in a mount namespace of its own, which runs work when told to. */
typedef struct side{
	pid_t pid;
	int go;
}side;

static bool side_start(side*s,bool(*setup)(void),int(*work)(void)){
	int ready[2],go[2];
	char byte;
	if(pipe(ready)||pipe(go))return false;
	if(!(s->pid=fork())){
		close(go[1]);
		if(unshare(CLONE_NEWNS)||!setup()||write(ready[1],"u",1)!=1||read(go[0],&byte,1)!=1)_exit(100);
		_exit(work());
	}
	close(ready[1]);close(go[0]);
	const bool started=s->pid>0&&read(ready[0],&byte,1)==1;
	close(ready[0]);
	s->go=go[1];
	return started;
}

/* Lets the side run; whether it has not ended half a second later. */
static bool side_waits(side*s){
	struct pollfd ended={.fd=s->pid>0?pidfd_open(s->pid,0):-1,.events=POLLIN};
	const bool waits=ended.fd>=0&&write(s->go,"g",1)==1&&!poll(&ended,1,500);
	if(ended.fd>=0)close(ended.fd);
	return waits;
}

/* Puts a file system of its own on SAME, with folders of the names in the server's. */
static bool own_file_system(void){
	return !mount("tmpfs",SAME,"tmpfs",0,"size=1m")&&!mkdir(SAME "/a",0755)&&
		!mkdir(SAME "/a/sub",0755)&&!mkdir(SAME "/dir",0755)&&!mkdir(SAME "/dir/inner",0755)&&
		!mount("tmpfs",SAME "/dir/inner","tmpfs",0,"size=64k")&&touch(SAME "/dir/inner/marker");
}

static int own_changes(void){
	if(mount("tmpfs",SAME "/a/sub","tmpfs",0,"size=64k"))return 1;
	if(umount(SAME "/a/sub"))return 2;
	if(rename(SAME "/a",SAME "/c"))return 3;
	if(rename(SAME "/c",SAME "/a"))return 4;
	if(rmdir(SAME "/a/sub"))return 5;
	if(rmdir(SAME "/a"))return 6;
	return unshare(CLONE_NEWNS)?7:0;
}

static int own_walks(void){
	struct timespec from,to;
	struct stat st;
	clock_gettime(CLOCK_MONOTONIC,&from);
	if(stat(SAME "/dir/inner/marker",&st))return 1;
	if(!touch(SAME "/dir/inner/new"))return 2;
	if(mkdir(SAME "/dir/new",0755))return 3;
	clock_gettime(CLOCK_MONOTONIC,&to);
	// a walk held by a mark gives up only after a second
	const long ms=(to.tv_sec-from.tv_sec)*1000+(to.tv_nsec-from.tv_nsec)/1000000;
	return ms<500?0:4;
}

/* The server's rename is nothing to a namespace which has other files at those paths. */
static void unrelated_case(bool walks){
	peer p;
	side other;
	char byte;
	if(!side_start(&other,own_file_system,walks?own_walks:own_changes)){
		check(false,"a namespace with a file system of its own");
		return;
	}
	if(!peer_start_at(&p,true,SAME)){check(false,"mount a server which never answers a rename");return;}
	// a mount below the renamed folder, so that paths are marked while it moves
	if(walks)check(!mount("tmpfs",SAME "/dir/inner","tmpfs",0,"size=64k"),"a mount below the folder");
	const pid_t child=fork();
	if(!child)_exit(rename(walks?SAME "/dir":SAME "/a",walks?SAME "/d2":SAME "/b")?errno:0);
	check(child>0&&read(p.entered,&byte,1)==1,"the server has the rename");
	check(write(other.go,"g",1)==1&&ends(other.pid,NULL),walks?
		"walks of the same paths elsewhere do not wait":
		"mounts, renames and removals of the same paths elsewhere do not wait");
	close(other.go);
	check(write(p.never,"g",1)==1&&ends(child,NULL),"the rename goes through");
	if(walks)check(!umount(SAME "/d2/inner"),"what was mounted below has moved");
	check(!umount(SAME),"the mount can be taken down");
	(void)ends(p.pid,NULL);
	close(p.entered);close(p.never);
}

/*
 * Mounts on the working folder, which after the rename either succeeds or finds
 * the folder gone: either way a mount is then found, or made, at the new name.
 */
static int settled(const char*renamed_to){
	const bool made=!mount("tmpfs",".","tmpfs",0,"size=64k");
	if(!made&&errno!=ENOENT)return errno;
	if(chdir("/"))return errno;
	if(!made&&mount("tmpfs",renamed_to,"tmpfs",0,"size=64k"))return 100+errno;
	return umount(renamed_to)?150+errno:0;
}

/* The targets are held as the working folder: a walk by name would find the new one. */
static bool shared_setup(void){
	return !chdir(SAME "/dir/inner");
}

static int shared_mount(void){
	return settled(SAME "/d2/inner");
}

static bool nested_setup(void){
	return !mount("tmpfs",SAME "/dir/inner","tmpfs",0,"size=64k")&&!mkdir(SAME "/dir/inner/y",0755)&&
		!chdir(SAME "/dir/inner/y");
}

static int nested_mount(void){
	const int r=settled(SAME "/d2/inner/y");
	// the one mounted before has moved along
	return r?r:umount(SAME "/d2/inner")?200+errno:0;
}

/*
 * A namespace which sees the server's files waits, and what it has mounted
 * below them moves with the folder; nested has one on a file system of its own.
 */
static void shared_case(bool nested){
	peer p;
	side other;
	char byte;
	if(!peer_start_at(&p,true,SAME)){check(false,"mount a server which holds a rename");return;}
	if(!side_start(&other,nested?nested_setup:shared_setup,nested?nested_mount:shared_mount)){
		check(false,"a namespace which shares the mount");
		return;
	}
	const pid_t child=fork();
	if(!child)_exit(rename(SAME "/dir",SAME "/d2")?errno:0);
	check(child>0&&read(p.entered,&byte,1)==1,"the server has the rename");
	check(side_waits(&other),nested?
		"a mount on a file system under the folder waits for the rename":
		"a mount below the folder in another namespace waits for the rename");
	check(write(p.never,"g",1)==1&&ends(child,NULL),"the rename goes through");
	int ended=0;
	const bool moved=ends(other.pid,&ended);
	if(!moved)printf("  side status %d\n",ended);
	check(moved,"and then the mount is where the folder is");
	close(other.go);
	check(!umount(SAME),"unmount it");
	(void)ends(p.pid,NULL);
	close(p.entered);close(p.never);
}

/* Unshares once told to, and then finds its copy where the rename left it. */
static pid_t cloner(const int go[2],int done){
	const pid_t child=fork();
	char byte;
	if(child)return child;
	if(read(go[0],&byte,1)!=1)_exit(100);
	if(unshare(CLONE_NEWNS))_exit(errno);
	if(write(done,"u",1)!=1)_exit(101);
	_exit(umount(SAME "/d2/inner")?150+errno:0);
}

/* Whether no unshare has returned half a second from now. */
static bool none_copied(int done){
	struct pollfd copied={.fd=done,.events=POLLIN};
	return !poll(&copied,1,500);
}

/* Changes of names which need no mount: no unshare is to stand in their way. */
static bool local_changes(void){
	const pid_t child=fork();
	if(!child){
		if(!touch(LOCAL "/one")||rename(LOCAL "/one",LOCAL "/two"))_exit(1);
		if(mkdir(LOCAL "/folder",0755)||rmdir(LOCAL "/folder"))_exit(2);
		_exit(unlink(LOCAL "/two")?3:0);
	}
	return ends(child,NULL);
}

/* A rename with no mount below it leaves a copy nothing to miss. */
static void plain_clone_case(void){
	peer p;
	char byte;
	if(!peer_start_at(&p,true,SAME)){check(false,"mount a server which holds a rename");return;}
	const pid_t child=fork();
	if(!child)_exit(rename(SAME "/dir",SAME "/d2")?errno:0);
	check(child>0&&read(p.entered,&byte,1)==1,"the server has the rename");
	const pid_t copy=fork();
	if(!copy)_exit(unshare(CLONE_NEWNS)?errno:0);
	check(ends(copy,NULL),"unsharing does not wait for a rename with nothing mounted below");
	check(write(p.never,"g",1)==1&&ends(child,NULL),"the rename goes through");
	check(!umount(SAME),"unmount it");
	(void)ends(p.pid,NULL);
	close(p.entered);close(p.never);
}

/* A namespace copied during a rename would keep the old paths, so the copy waits. */
static void clone_case(void){
	peer p;
	char byte;
	int status=0,go[2],done[2];
	if(!peer_start_at(&p,true,SAME)){check(false,"mount a server which holds a rename");return;}
	check(!mount("tmpfs",SAME "/dir/inner","tmpfs",0,"size=64k"),"a mount below the folder");
	const pid_t child=fork();
	if(!child)_exit(rename(SAME "/dir",SAME "/d2")?errno:0);
	check(child>0&&read(p.entered,&byte,1)==1,"the server has the rename");
	if(pipe(go)||pipe(done)){check(false,"two pipes");return;}
	const pid_t killed=cloner(go,done[1]);
	check(write(go[1],"g",1)==1&&none_copied(done[0]),"unsharing waits for the rename");
	check(local_changes(),"renames and removals elsewhere go on while it does");
	if(killed>0)(void)kill(killed,SIGKILL);
	(void)ends(killed,&status);
	check(WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL,"and can be killed while it does");
	const pid_t copy=cloner(go,done[1]);
	check(write(go[1],"g",1)==1&&none_copied(done[0]),"another waits as well");
	check(write(p.never,"g",1)==1&&ends(child,NULL),"the rename goes through");
	check(ends(copy,NULL),"and the copy has the mount at its new path");
	close(go[0]);close(go[1]);close(done[0]);close(done[1]);
	check(!umount(SAME "/d2/inner"),"unmount below");
	check(!umount(SAME),"unmount it");
	(void)ends(p.pid,NULL);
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
	mkdir(SAME,0755);
	shared_case(false);
	shared_case(true);
	unrelated_case(false);
	unrelated_case(true);
	clone_case();
	plain_clone_case();
	(void)umount(LOCAL);(void)umount(BACK);
	rmdir(SAME);rmdir(MNT);rmdir(BACK);rmdir(LOCAL);rmdir(SPARE);rmdir(ROOT);
}
