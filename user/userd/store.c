/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"
#include<crc.h>
#include<errno.h>
#include<fcntl.h>
#include<stddef.h>
#include<stdio.h>
#include<string.h>
#include<sys/random.h>
#include<sys/stat.h>
#include<unistd.h>

#define DIR_FLAGS (O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)
#define FILE_FLAGS (O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)

struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

static_assert(offsetof(struct linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

struct catalog_file{
	unsigned char magic[8],instance[16];
	struct user_catalog catalog;
	uint32_t checksum,reserved;
};

static int transfer(int fd,void*buf,size_t len,int writing){
	char*p=buf;
	while(len){
		ssize_t n=writing?write(fd,p,len):read(fd,p,len);
		if(n<0&&errno==EINTR)continue;
		if(n<=0)return n?-errno:-EIO;
		p+=n;len-=n;
	}
	return 0;
}

static int read_private(int dir,const char*name,void*buf,size_t len){
	struct stat st;
	int fd=openat(dir,name,O_RDONLY|FILE_FLAGS),r;
	if(fd<0)return -errno;
	if(fstat(fd,&st)<0)r=-errno;
	else if(!S_ISREG(st.st_mode)||st.st_uid||st.st_gid||st.st_nlink!=1||
	        (st.st_mode&07777)!=0600||st.st_size!=(off_t)len)r=-EIO;
	else r=transfer(fd,buf,len,0);
	close(fd);
	return r;
}

static int write_new(int dir,const char*name,void*buf,size_t len){
	int fd=openat(dir,name,O_CREAT|O_EXCL|O_WRONLY|FILE_FLAGS,0600),r;
	if(fd<0)return -errno;
	r=transfer(fd,buf,len,1);
	if(!r&&(fchmod(fd,0600)<0||fsync(fd)<0))r=-errno;
	if(close(fd)<0&&!r)r=-errno;
	return r;
}

static int trusted_dir(int fd,int mode){
	struct stat st;
	if(fstat(fd,&st)<0)return -errno;
	if(!S_ISDIR(st.st_mode)||st.st_uid||st.st_gid||(st.st_mode&0022)||
	   (mode>=0&&(st.st_mode&07777)!=(unsigned)mode))return -EACCES;
	return 0;
}

void user_store_close(struct user_store*s){
	if(s->metadata>=0)close(s->metadata);
	if(s->homes>=0)close(s->homes);
	*s=(struct user_store){.metadata=-1,.homes=-1};
}

static int same_revision(struct user_store*s,uint64_t expect){
	if(geteuid()||s->metadata<0||s->homes<0)return -EACCES;
	return expect==s->catalog.rev?0:-ESTALE;
}

int user_store_commit(struct user_store*s,uint64_t expect,struct user_catalog*next){
	struct catalog_file disk={.magic="AUXUSR1"};
	int r=same_revision(s,expect);
	if(r)return r;
	if(expect>=INT64_MAX)return -ENOSPC;
	next->rev=expect+1;
	if(!user_catalog_valid(next)||next->high<s->catalog.high)return -EINVAL;
	memcpy(disk.instance,s->instance,sizeof(disk.instance));
	disk.catalog=*next;
	disk.checksum=crc32(&disk,offsetof(struct catalog_file,checksum));
	if(unlinkat(s->metadata,"catalog.new",0)<0&&errno!=ENOENT)r=-errno;
	if(!r)r=write_new(s->metadata,"catalog.new",&disk,sizeof(disk));
	if(!r&&renameat(s->metadata,"catalog.new",s->metadata,"catalog")<0)r=-errno;
	if(!r&&fsync(s->metadata)<0)r=-errno;
	if(r){user_store_close(s);return r;}
	s->catalog=*next;
	return 0;
}

static void home_name(char name[16],uint32_t id){
	snprintf(name,16,"%u",id);
}

static int home_empty(int fd){
	union{uint64_t align;char bytes[1024];}buffer;
	int r=0;
	for(;;){
		ssize_t length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)),offset=0;
		if(length<0&&errno==EINTR)continue;
		if(length<0){r=-errno;break;}
		if(!length)break;
		while(offset<length){
			size_t header=offsetof(struct linux_dirent64,name);
			struct linux_dirent64*entry=(void*)(buffer.bytes+offset);
			if((size_t)(length-offset)<header||entry->reclen<header+1||
			   entry->reclen>(size_t)(length-offset)||(entry->reclen&7)||
			   !memchr(entry->name,0,entry->reclen-header)){r=-EIO;goto out;}
			offset+=entry->reclen;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			r=-ENOTEMPTY;
			goto out;
		}
	}
out:
	close(fd);
	return r;
}

static int open_home(struct user_store*s,const struct user_domain*d,struct stat*st){
	char name[16];
	home_name(name,d->id);
	int fd=openat(s->homes,name,DIR_FLAGS);
	if(fd<0)return -errno;
	struct stat parent;
	int r=0;
	if(fstat(fd,st)<0||fstat(s->homes,&parent)<0)r=-errno;
	else if((d->ino&&d->ino!=st->st_ino)||st->st_dev!=parent.st_dev)r=-EACCES;
	if(r){close(fd);return r;}
	return fd;
}

static int finish_create(struct user_store*s,unsigned index){
	struct user_catalog next=s->catalog;
	struct user_domain*d=next.domains+index;
	char name[16];
	struct stat st;
	uid_t uid=USER_UID_BASE+d->id;
	int r=user_uid_available(uid),fd;
	if(r)return r;
	home_name(name,d->id);
	fd=open_home(s,d,&st);
	if(fd==-ENOENT&&!d->ino){
		if(mkdirat(s->homes,name,0700)<0)return -errno;
		fd=open_home(s,d,&st);
	}
	if(fd<0)return fd;
	/* An intent precedes mkdir in this exclusively managed parent. Pin the
	 * inode durably before assigning its owner. */
	if(!d->ino){
		if(st.st_uid||st.st_gid){r=-EEXIST;goto out;}
		d->ino=st.st_ino;
		if(fsync(s->homes)<0){r=-errno;goto out;}
		if((r=user_store_commit(s,s->catalog.rev,&next)))goto out;
	}
	if(st.st_uid||st.st_gid){
		if(st.st_uid!=uid||st.st_gid!=uid){r=-EACCES;goto out;}
	}
	if(fchmod(fd,0700)<0){r=-errno;goto out;}
	if(!st.st_uid&&!st.st_gid&&fchown(fd,uid,uid)<0){r=-errno;goto out;}
	if(fsync(fd)<0){r=-errno;goto out;}
	d->state=DOMAIN_READY;
	r=user_store_commit(s,s->catalog.rev,&next);
out:
	close(fd);
	return r;
}

static int finish_remove(struct user_store*s,unsigned index){
	struct user_catalog next=s->catalog;
	const struct user_domain*d=next.domains+index;
	struct stat st;
	char name[16];
	uid_t uid=USER_UID_BASE+d->id;
	int fd=open_home(s,d,&st);
	if(fd>=0){
		close(fd);
		if(st.st_uid!=uid||st.st_gid!=uid)return -EACCES;
		home_name(name,d->id);
		if(unlinkat(s->homes,name,AT_REMOVEDIR)<0)return -errno;
	}else if(fd!=-ENOENT)return fd;
	if(fsync(s->homes)<0)return -errno;
	memmove(next.domains+index,next.domains+index+1,(next.count-index-1)*sizeof(*d));
	memset(next.domains+--next.count,0,sizeof(*d));
	return user_store_commit(s,s->catalog.rev,&next);
}

static int verify_ready_home(struct user_store*s,const struct user_domain*d,int check_mode){
	struct stat st;
	uid_t uid=USER_UID_BASE+d->id;
	int fd=open_home(s,d,&st);
	if(fd<0)return fd;
	close(fd);
	if(st.st_uid!=uid||st.st_gid!=uid||(check_mode&&(st.st_mode&07777)!=0700))return -EACCES;
	return user_uid_available(uid);
}

static int verify_remove_home(struct user_store*s,const struct user_domain*d){
	struct stat st;
	uid_t uid=USER_UID_BASE+d->id;
	int fd=open_home(s,d,&st);
	if(fd==-ENOENT)return 0;
	if(fd<0)return fd;
	if(st.st_uid!=uid||st.st_gid!=uid){
		close(fd);
		return -EACCES;
	}
	return home_empty(fd);
}

static int reconcile(struct user_store*s){
	const struct user_catalog*c=&s->catalog;
	unsigned pending=c->count;
	for(unsigned i=0;i<c->count;i++){
		const struct user_domain*d=c->domains+i;
		if(d->state==DOMAIN_READY){
			int r=verify_ready_home(s,d,0);
			if(r)return r;
		}else{
			if(pending!=c->count)return -EIO;
			pending=i;
		}
	}
	if(pending==c->count)return 0;
	return c->domains[pending].state==DOMAIN_CREATING?
		finish_create(s,pending):finish_remove(s,pending);
}

static int require_absent(int parent){
	struct stat st;
	if(fstatat(parent,"users",&st,AT_SYMLINK_NOFOLLOW)==0)return -EEXIST;
	return errno==ENOENT?0:-errno;
}

int user_store_open(struct user_store*s,int var,int home,int initialize){
	struct catalog_file disk;
	int r;
	*s=(struct user_store){.metadata=-1,.homes=-1};
	if(geteuid())return -EACCES;
	if((r=trusted_dir(var,-1))||(r=trusted_dir(home,-1)))return r;
	if(initialize){
		if((r=require_absent(var))||(r=require_absent(home)))return r;
		if(mkdirat(var,"users",0700)<0)return -errno;
		if(mkdirat(home,"users",0711)<0)return -errno;
	}
	if((s->metadata=openat(var,"users",DIR_FLAGS))<0||
	   (s->homes=openat(home,"users",DIR_FLAGS))<0){r=-errno;goto fail;}
	if(initialize&&(fchmod(s->homes,0711)<0||fchmod(s->metadata,0700)<0)){r=-errno;goto fail;}
	if((r=trusted_dir(s->metadata,0700))||(r=trusted_dir(s->homes,0711)))goto fail;
	if(initialize){
		ssize_t n=getrandom(s->instance,sizeof(s->instance),0);
		if(n!=sizeof(s->instance)){r=n<0?-errno:-EIO;goto fail;}
		if((r=write_new(s->homes,".instance",s->instance,sizeof(s->instance))))goto fail;
		if(fsync(s->homes)<0||fsync(home)<0||fsync(var)<0){r=-errno;goto fail;}
		struct user_catalog initial={0};
		if((r=user_store_commit(s,0,&initial)))goto fail;
		return 0;
	}
	if((r=read_private(s->homes,".instance",s->instance,sizeof(s->instance)))||
	   (r=read_private(s->metadata,"catalog",&disk,sizeof(disk))))goto fail;
	if(memcmp(disk.magic,"AUXUSR1",8)||memcmp(disk.instance,s->instance,sizeof(s->instance))||
	   disk.reserved||disk.checksum!=crc32(&disk,offsetof(struct catalog_file,checksum))||
	   !user_catalog_valid(&disk.catalog)){r=-EIO;goto fail;}
	s->catalog=disk.catalog;
	if(!(r=reconcile(s)))return 0;
fail:
	user_store_close(s);
	return r;
}

int user_store_create(struct user_store*s,uint64_t expect,uint32_t parent,const char*label,uint32_t*id){
	struct user_catalog next=s->catalog;
	struct stat st;
	char name[16];
	int r=same_revision(s,expect);
	if(r)return r;
	if(!id)return -EINVAL;
	if(parent){
		const struct user_domain*p=user_catalog_find(&s->catalog,parent);
		if(!p)return -ENOENT;
		if(p->state!=DOMAIN_READY)return -EBUSY;
		if((r=user_store_domain_ready(s,parent)))return r;
	}
	if((r=user_catalog_add(&next,parent,label))||(r=user_uid_available(USER_UID_BASE+next.high)))return r;
	home_name(name,next.high);
	if(fstatat(s->homes,name,&st,AT_SYMLINK_NOFOLLOW)==0)return -EEXIST;
	if(errno!=ENOENT)return -errno;
	if((r=user_store_commit(s,expect,&next))||(r=finish_create(s,next.count-1)))return r;
	*id=next.high;
	return 0;
}

int user_store_remove(struct user_store*s,uint64_t expect,uint32_t id){
	struct user_catalog next=s->catalog;
	int r=same_revision(s,expect);
	if(r)return r;
	const struct user_domain*d=user_catalog_find(&next,id);
	if(!d)return -ENOENT;
	for(unsigned i=0;i<next.count;i++)if(next.domains[i].state!=DOMAIN_READY)return -EBUSY;
	for (unsigned int i = 0; i < next.count; i++)
		if (next.domains[i].parent == id)
			return -EBUSY;
	unsigned pos=d-next.domains;
	if((r=verify_remove_home(s,d)))return r;
	next.domains[pos].state=DOMAIN_DELETING;
	if((r=user_store_commit(s,expect,&next)))return r;
	return finish_remove(s,pos);
}

static int ready_revision(struct user_store *s, uint64_t expect)
{
	int r = same_revision(s, expect);

	if (r)
		return r;
	for (unsigned int i = 0; i < s->catalog.count; i++)
		if (s->catalog.domains[i].state != DOMAIN_READY)
			return -EBUSY;
	return 0;
}

int user_store_quiet(struct user_store *s, uint64_t expect, uint32_t id, int quiet)
{
	const struct user_domain *d;
	struct user_catalog next;
	int r = ready_revision(s, expect);

	if (r)
		return r;
	d = user_catalog_find(&s->catalog, id);
	if (!d)
		return -ENOENT;
	if (!d->parent || (quiet != 0 && quiet != 1))
		return -EINVAL;
	if (d->quiet == (unsigned int)quiet)
		return 0;
	next = s->catalog;
	next.domains[d - s->catalog.domains].quiet = quiet;
	return user_store_commit(s, expect, &next);
}

int user_store_domain_ready(struct user_store*s,uint32_t id){
	int r=same_revision(s,s->catalog.rev);
	if(r)return r;
	const struct user_domain*d=user_catalog_find(&s->catalog,id);
	if(!d)return -ENOENT;
	if(d->state!=DOMAIN_READY)return -EBUSY;
	return verify_ready_home(s,d,1);
}
