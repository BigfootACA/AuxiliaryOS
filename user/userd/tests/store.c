/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../internal.h"
#include "work-profile.h"
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

extern void ktest_check(bool ok,const char*what);

#define DIR (O_RDONLY|O_NOFOLLOW|O_DIRECTORY|O_CLOEXEC)

/* Exercise DAC from pathname lookup, without privileged directory handles. */
static int as_owner(const char*base,uint32_t own,uint32_t other,int creating){
	char a[128],b[128],byte=0;
	snprintf(a,sizeof(a),"%s/home/users/%u/marker",base,own);
	snprintf(b,sizeof(b),"%s/home/users/%u/marker",base,other);
	pid_t pid=fork();
	if(!pid){
		uid_t uid=USER_UID_BASE+own;
		if(close_range(3,~0U,0)||setgroups(0,NULL)||setresgid(uid,uid,uid)||
		   setresuid(uid,uid,uid))_exit(1);
		int fd=open(a,creating?O_CREAT|O_EXCL|O_WRONLY:O_RDONLY,0600);
		char want='A'+own;
		if(fd<0||(creating?write(fd,&want,1):read(fd,&byte,1))!=1||(!creating&&byte!=want))_exit(2);
		close(fd);
		if(open(b,O_RDONLY)>=0||errno!=EACCES||open(b,O_WRONLY|O_CREAT,0600)>=0||errno!=EACCES)_exit(3);
		_exit(0);
	}
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static int denied_create(struct user_store*s,uint32_t own){
	pid_t pid=fork();
	if(!pid){
		uid_t uid=USER_UID_BASE+own;
		uint32_t id=0;
		if(setgroups(0,NULL)||setresgid(uid,uid,uid)||setresuid(uid,uid,uid))_exit(1);
		_exit(user_store_create(s,s->catalog.rev,0,"Other",&id)!=-EACCES||
			openat(s->metadata,"catalog",O_RDONLY)>=0||errno!=EACCES);
	}
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static int owner_chmod(const char*base,uint32_t own,mode_t mode){
	char path[128];
	snprintf(path,sizeof(path),"%s/home/users/%u",base,own);
	pid_t pid=fork();
	if(!pid){
		uid_t uid=USER_UID_BASE+own;
		if(close_range(3,~0U,0)||setgroups(0,NULL)||setresgid(uid,uid,uid)||
		   setresuid(uid,uid,uid)||chmod(path,mode))_exit(1);
		_exit(0);
	}
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static int owner_unlink(const char*base,uint32_t own,const char*name){
	char path[128];
	snprintf(path,sizeof(path),"%s/home/users/%u/%s",base,own,name);
	pid_t pid=fork();
	if(!pid){
		uid_t uid=USER_UID_BASE+own;
		if(close_range(3,~0U,0)||setgroups(0,NULL)||setresgid(uid,uid,uid)||
		   setresuid(uid,uid,uid)||unlink(path))_exit(1);
		_exit(0);
	}
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

void test_user_store(void){
	char base[64],marker[128];
	struct user_store s={.metadata=-1,.homes=-1};
	struct stat before,after;
	uint32_t a=0,b=0,w=0,replacement=0;
	int top=-1,var=-1,home=-1,fd=-1,r;
	snprintf(base,sizeof(base),"/tmp/user-store-%d",getpid());
	if(mkdir(base,0711)<0||(top=open(base,DIR))<0||fchmod(top,0711)<0||
	   mkdirat(top,"var",0700)<0||mkdirat(top,"home",0711)<0||
	   (var=openat(top,"var",DIR))<0||(home=openat(top,"home",DIR))<0||fchmod(home,0711)<0){
		ktest_check(false,"create isolated store fixture");goto out;
	}
	ktest_check(user_store_open(&s,var,home,0)==-ENOENT,"missing store is never implicitly initialized");
	if(mkdirat(home,"users",0711)<0){ktest_check(false,"prepare occupied home parent");goto out;}
	r=user_store_open(&s,var,home,1);
	ktest_check(r==-EEXIST&&fstatat(var,"users",&after,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT,
		"initialization refuses an occupied home tree without claiming metadata");
	if(r!=-EEXIST||unlinkat(home,"users",AT_REMOVEDIR)<0)goto out;
	if(unlinkat(var,"users",AT_REMOVEDIR)<0&&errno!=ENOENT)goto out;
	ktest_check(user_uid_available(0)==-EEXIST,"an existing system identity is reserved");
	r=user_store_open(&s,var,home,1);
	ktest_check(!r,"explicit initialization creates a fresh store");
	if(r)goto out;
	r=user_store_create(&s,s.catalog.rev,0,"One",&a);
	if(!r)r=user_store_create(&s,s.catalog.rev,a,"Work",&w);
	if(!r)r=user_store_create(&s,s.catalog.rev,0,"Two",&b);
	ktest_check(!r&&a==1&&w==2&&b==3,"two full accounts and a distinct work identity");
	if(r)goto out;
	uint64_t rev=s.catalog.rev;
	ktest_check(denied_create(&s,a),"a managed UID cannot create users or read the catalog with inherited fds");
	ktest_check(user_store_create(&s,rev-1,0,"Stale",&replacement)==-ESTALE&&
		s.catalog.rev==rev,"stale create leaves the catalog unchanged");
	ktest_check(as_owner(base,a,b,1)&&as_owner(base,b,a,1)&&as_owner(base,a,b,0)&&
		as_owner(base,b,a,0),"both actual users retain their own marker and cannot access the other HOME");
	snprintf(marker,sizeof(marker),"%s/home/users/%u/marker",base,a);
	if(stat(marker,&before)<0){ktest_check(false,"stat the first user's marker");goto out;}
	user_store_close(&s);
	r=user_store_open(&s,var,home,0);
	ktest_check(!r&&s.catalog.count==3&&s.catalog.high==3&&s.catalog.rev==rev&&
		s.catalog.domains[1].quiet&&s.catalog.domains[1].parent==a,"reload preserves identities and initial work state");
	if(r)goto out;
	r = test_work_profile(&s, var, home, a, w);
	ktest_check(!r, "work profile storage tests completed");
	if (r)
		goto out;
	rev = s.catalog.rev;
	struct user_catalog next=s.catalog;
	next.domains[1].state=DOMAIN_DELETING;
	next.domains[2].state=DOMAIN_DELETING;
	ktest_check(user_store_commit(&s,rev,&next)==-EINVAL&&s.catalog.rev==rev,
		"two pending retirements are rejected without changing the catalog");
	next.domains[2].state=DOMAIN_READY;
	r=user_store_commit(&s,rev,&next);
	ktest_check(!r,"interrupt retirement of the middle domain after its intent is durable");
	if(r)goto out;
	user_store_close(&s);
	if(!owner_chmod(base,b,0755)){ktest_check(false,"managed user changes its HOME mode");goto out;}
	r=user_store_open(&s,var,home,0);
	rev=s.catalog.rev;
	ktest_check(!r&&s.catalog.count==2&&s.catalog.rev==next.rev+1&&
		fstatat(home,"users/2",&after,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT&&
		user_store_create(&s,rev,b,"Blocked",&replacement)==-EACCES&&s.catalog.rev==rev,
		"a permissive HOME quarantines only its domain and does not block recovery");
	if(r)goto out;
	user_store_close(&s);
	if(!owner_chmod(base,b,0700)){ktest_check(false,"managed user restores its HOME mode");goto out;}
	r=user_store_open(&s,var,home,0);
	ktest_check(!r&&s.catalog.count==2&&s.catalog.rev==next.rev+1&&!user_catalog_find(&s.catalog,w)&&
		fstatat(home,"users/2",&after,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT&&as_owner(base,b,a,0),
		"repairing HOME restores the quarantined domain");
	if(!r)r=user_store_create(&s,s.catalog.rev,a,"Work",&replacement);
	ktest_check(!r&&replacement>w&&!stat(marker,&after)&&before.st_ino==after.st_ino&&
		as_owner(base,a,b,0),"retired serial stays retired and its parent's marker survives");
	if(r)goto out;
	r=user_store_remove(&s,s.catalog.rev,replacement);
	ktest_check(!r&&!user_catalog_find(&s.catalog,replacement),"normal retirement removes the replacement domain");
	if(r)goto out;
	char name[16];
	snprintf(name,sizeof(name),"%u",s.catalog.high+1);
	rev=s.catalog.rev;
	if(symlinkat(marker,s.homes,name)<0){ktest_check(false,"prepare a home collision");goto out;}
	ktest_check(user_store_create(&s,rev,0,"Collision",&replacement)==-EEXIST&&s.catalog.rev==rev&&
		!stat(marker,&after)&&before.st_uid==after.st_uid&&before.st_ino==after.st_ino,
		"a pre-existing symlink is not assigned as a home");
	if(unlinkat(s.homes,name,0)<0)goto out;
	if(mkdirat(s.homes,name,0700)<0||fchownat(s.homes,name,42,42,AT_SYMLINK_NOFOLLOW)<0){
		ktest_check(false,"prepare a foreign directory");goto out;
	}
	ktest_check(user_store_create(&s,rev,0,"Collision",&replacement)==-EEXIST&&s.catalog.rev==rev&&
		!fstatat(s.homes,name,&after,AT_SYMLINK_NOFOLLOW)&&after.st_uid==42,
		"creation never takes over an unfamiliar directory");
	if(unlinkat(s.homes,name,AT_REMOVEDIR)<0)goto out;
	next=s.catalog;
	r=user_catalog_add(&next,0,"Interrupted");
	if(!r)r=user_store_commit(&s,rev,&next);
	if(!r){user_store_close(&s);r=user_store_open(&s,var,home,0);}
	ktest_check(!r&&s.catalog.high==next.high&&s.catalog.domains[s.catalog.count-1].state==DOMAIN_READY,
		"restart completes the recorded creation without issuing a new serial");
	if(r)goto out;
	next=s.catalog;
	next.domains[next.count-1].state=DOMAIN_DELETING;
	r=user_store_commit(&s,next.rev,&next);
	if(!r){user_store_close(&s);r=user_store_open(&s,var,home,0);}
	ktest_check(!r&&s.catalog.high==next.high&&!user_catalog_find(&s.catalog,next.high)&&
		as_owner(base,a,b,0),"restart finishes an interrupted retirement without touching another owner");
	if(r)goto out;
	uint32_t bad=0,fresh=0;
	r=user_store_create(&s,s.catalog.rev,0,"Guarded",&bad);
	ktest_check(!r&&as_owner(base,bad,b,1),"prepare a nonempty guarded HOME");
	if(r)goto out;
	rev=s.catalog.rev;
	ktest_check(user_store_remove(&s,rev,bad)==-ENOTEMPTY&&s.catalog.rev==rev&&
		user_catalog_find(&s.catalog,bad)->state==DOMAIN_READY,
		"nonempty removal is rejected before publishing deletion intent");
	user_store_close(&s);
	r=user_store_open(&s,var,home,0);
	ktest_check(!r&&user_catalog_find(&s.catalog,bad)->state==DOMAIN_READY,
		"a rejected nonempty removal leaves the store openable");
	if(r)goto out;
	if(!owner_chmod(base,bad,0711)){ktest_check(false,"guarded user changes HOME mode");goto out;}
	rev=s.catalog.rev;
	ktest_check(user_store_create(&s,rev,bad,"Work",&replacement)==-EACCES&&s.catalog.rev==rev,
		"a permissive HOME rejects work in its domain without changing the catalog");
	r=user_store_create(&s,rev,0,"Fresh",&fresh);
	ktest_check(!r&&fresh>bad,"another domain remains manageable after HOME quarantine");
	if(r)goto out;
	snprintf(name,sizeof(name),"%u",bad);
	ktest_check(owner_unlink(base,bad,"marker")&&user_store_remove(&s,s.catalog.rev,bad)==0&&
		!user_catalog_find(&s.catalog,bad)&&fstatat(home,name,&after,AT_SYMLINK_NOFOLLOW)<0,
		"root removes an empty HOME after its owner changes the mode");
	if(user_store_remove(&s,s.catalog.rev,fresh))goto out;
	int meta=dup(s.metadata);
	if(meta<0||renameat(meta,"catalog",meta,"held")<0){ktest_check(false,"set aside catalog");if(meta>=0)close(meta);goto out;}
	user_store_close(&s);
	ktest_check(user_store_open(&s,var,home,0)==-ENOENT&&user_store_open(&s,var,home,1)==-EEXIST,
		"a missing catalog cannot recycle identities over existing homes");
	r=renameat(meta,"held",meta,"catalog");
	close(meta);
	if(r||user_store_open(&s,var,home,0)){ktest_check(false,"restore catalog fixture");goto out;}
	fd=openat(s.metadata,"catalog",O_WRONLY|O_NOFOLLOW);
	if(fd<0||write(fd,"bad",3)!=3){ktest_check(false,"inject catalog damage");goto out;}
	close(fd);fd=-1;
	user_store_close(&s);
	ktest_check(user_store_open(&s,var,home,0)==-EIO&&user_store_open(&s,var,home,1)==-EEXIST&&
		!stat(marker,&after)&&before.st_ino==after.st_ino,"damaged catalog is not reset over existing users");
out:
	if(fd>=0)close(fd);
	user_store_close(&s);
	if(home>=0)close(home);
	if(var>=0)close(var);
	if(top>=0)close(top);
}
