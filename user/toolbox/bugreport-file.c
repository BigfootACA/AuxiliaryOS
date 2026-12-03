/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bugreport-file.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/random.h>
#include<unistd.h>

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1
#endif

struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
} cdecl_attr_packed;


int bugreport_open_temp(int dirfd,const char*name){
	return openat(dirfd,name,
		O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
}

int bugreport_open_parent(const char*path,char**copy,char**name){
	char *part,*slash;
	int dirfd=-1,next;
	size_t length;
	*copy=NULL;
	*name=NULL;
	if(!path||!*path){errno=EINVAL;return -1;}
	length=strlen(path);
	if(path[length-1]=='/'){errno=EINVAL;return -1;}
	if(!(*copy=strdup(path)))return -1;
	part=*copy;
	if(*part=='/'){
		while(*part=='/')part++;
		dirfd=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	}else dirfd=open(".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(dirfd<0)goto fail;
	for(;;){
		slash=strchr(part,'/');
		if(slash)*slash='\0';
		if(!*part||!strcmp(part,"..")){errno=EINVAL;goto fail;}
		if(!strcmp(part,".")){
			if(!slash){errno=EINVAL;goto fail;}
			part=slash+1;
			while(*part=='/')part++;
			if(!*part){errno=EINVAL;goto fail;}
			continue;
		}
		if(!slash){
			*name=part;
			return dirfd;
		}
		if((next=openat(dirfd,part,
		   O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)goto fail;
		close(dirfd);
		dirfd=next;
		part=slash+1;
		while(*part=='/')part++;
		if(!*part){errno=EINVAL;goto fail;}
	}
fail:
	if(dirfd>=0)close(dirfd);
	free(*copy);
	*copy=NULL;
	return -1;
}

static int open_output_at(int dirfd, const char *target, const char *temporary,
			  bugreport_output *out)
{
	struct stat st;
	int saved;

	*out = (bugreport_output){.fd = -1, .dirfd = -1};
	if (!strcmp(target, temporary)) {
		errno = EINVAL;
		return -1;
	}
	if (fstat(dirfd, &st) < 0)
		return -1;
	if (st.st_uid || ((st.st_mode & 0022) && !(st.st_mode & S_ISVTX))) {
		errno = EACCES;
		return -1;
	}
	if (fstatat(dirfd, target, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		errno = EEXIST;
		return -1;
	}
	if (errno != ENOENT)
		return -1;
	out->dirfd = fcntl(dirfd, F_DUPFD_CLOEXEC, 3);
	if (out->dirfd < 0)
		return -1;
	out->target = strdup(target);
	out->name = strdup(temporary);
	if (!out->name || !out->target)
		goto fail;
	out->fd = bugreport_open_temp(dirfd, temporary);
	if (out->fd >= 0 && fchmod(out->fd, 0600) == 0)
		return out->fd;
fail:
	saved = errno;
	bugreport_close_output(out, true);
	errno = saved;
	return -1;
}

int bugreport_open_output_at(int dirfd, const char *name, bugreport_output *out)
{
	/* The store lock protects the single staging file. */
	return open_output_at(dirfd, name, BUGREPORT_STORE_TEMP, out);
}

static int open_path(const char *path, bugreport_output *out, bool archive)
{
	char *copy, *leaf, temporary[48];
	unsigned long long nonce;
	struct stat st;
	int fd, rc = -1, saved, written;

	fd = bugreport_open_parent(path, &copy, &leaf);
	if (fd < 0)
		return -1;
	if (archive) {
		/* Only the collector holding the workspace lock can use this name. */
		if (!strcmp(leaf, BUGREPORT_ARCHIVE_TEMP)) {
			errno = EINVAL;
			goto done;
		}
		if (fstat(fd, &st) < 0)
			goto done;
		if (st.st_uid || ((st.st_mode & 0022) && !(st.st_mode & S_ISVTX))) {
			errno = EACCES;
			goto done;
		}
		if (fstatat(fd, BUGREPORT_ARCHIVE_TEMP, &st, AT_SYMLINK_NOFOLLOW) == 0) {
			if (!S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 0777) != 0600) {
				errno = EACCES;
				goto done;
			}
			if (unlinkat(fd, BUGREPORT_ARCHIVE_TEMP, 0) < 0)
				goto done;
		} else if (errno != ENOENT) {
			goto done;
		}
		rc = open_output_at(fd, leaf, BUGREPORT_ARCHIVE_TEMP, out);
	} else if (getentropy(&nonce, sizeof(nonce)) == 0) {
		written=snprintf(temporary,sizeof(temporary),
			".dropbox-export-%016llx.pending",nonce);
		if(written<0||(size_t)written>=sizeof(temporary))
			errno=ENAMETOOLONG;
		else rc=open_output_at(fd,leaf,temporary,out);
	}
done:
	saved = errno;
	close(fd);
	free(copy);
	errno = saved;
	return rc;
}

int bugreport_open_output(const char *path, bugreport_output *out)
{
	return open_path(path, out, false);
}

int bugreport_cleanup_output(const char *path)
{
	char *copy, *leaf, entries[1024];
	int dirfd;
	ssize_t length;
	struct stat target;

	dirfd=bugreport_open_parent(path,&copy,&leaf);
	if(dirfd<0)return -1;
	free(copy);
	if(fstatat(dirfd,leaf,&target,AT_SYMLINK_NOFOLLOW)<0&&errno!=ENOENT){
		int saved=errno;
		close(dirfd);errno=saved;return -1;
	}
	{
		struct stat parent;
		if(fstat(dirfd,&parent)<0||parent.st_uid||
			((parent.st_mode&0022)&&!(parent.st_mode&S_ISVTX))){
			int saved=errno?errno:EACCES;
			close(dirfd);errno=saved;return -1;
		}
	}
	while((length=getdents64(dirfd,entries,sizeof(entries)))>0)
		for(ssize_t offset=0;offset<length;){
			struct linux_dirent64*entry=(void*)(entries+offset);
			size_t name_bytes,name_len;
			char*terminator;
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
			   offset+entry->reclen>length){close(dirfd);errno=EBADMSG;return -1;}
			name_bytes=entry->reclen-
				offsetof(struct linux_dirent64,name);
			terminator=memchr(entry->name,0,name_bytes);
			if(!terminator){close(dirfd);errno=EBADMSG;return -1;}
			name_len=(size_t)(terminator-entry->name);
			offset+=entry->reclen;
			struct stat candidate,current;
			int candidate_fd=-1;
			bool suffix=name_len>=8&&
				!strcmp(entry->name+name_len-8,".pending");
			bool hex=true;
			if(name_len==32||name_len==40){
				size_t start=16;
				if(name_len==40&&!suffix)hex=false;
				for(size_t index=0;hex&&index<16;index++){
					char c=entry->name[start+index];
					hex=(c>='0'&&c<='9')||(c>='a'&&c<='f')||
						(c>='A'&&c<='F');
				}
			}else hex=false;
			if(name_len>=16&&!strncmp(entry->name,".dropbox-export-",16)&&hex&&
			   strcmp(entry->name,leaf)&&
			   (candidate_fd=openat(dirfd,entry->name,
				O_RDONLY|O_CLOEXEC|O_NOFOLLOW))>=0&&
			   fstat(candidate_fd,&candidate)==0&&S_ISREG(candidate.st_mode)&&
			   candidate.st_uid==0&&candidate.st_gid==0&&
			   (candidate.st_mode&07777)==0600&&
			   fstatat(dirfd,entry->name,&current,AT_SYMLINK_NOFOLLOW)==0&&
			   candidate.st_dev==current.st_dev&&candidate.st_ino==current.st_ino&&
			   current.st_uid==0&&current.st_gid==0&&
			   (current.st_mode&07777)==0600){
				int saved=0;
				if(unlinkat(dirfd,entry->name,0)<0&&errno!=ENOENT)
					saved=errno;
				if(close(candidate_fd)<0&&!saved)saved=errno;
				candidate_fd=-1;
				if(saved){
					close(dirfd);errno=saved;return -1;
				}
			}
			if(candidate_fd>=0)close(candidate_fd);
		}
	if(length<0){int saved=errno;close(dirfd);errno=saved;return -1;}
	return close(dirfd);
}

int bugreport_open_archive(const char *path, bugreport_output *out)
{
	return open_path(path, out, true);
}

int bugreport_close_output(bugreport_output *out, bool discard)
{
	int saved = 0;
	struct stat created, current;
	bool published = false;

	if (out->fd >= 0) {
		bool known = fstat(out->fd, &created) == 0;

		if (!known || (!discard && fsync(out->fd) < 0))
			saved = errno;
		if (close(out->fd) < 0 && !saved)
			saved = errno;
		if (known && fstatat(out->dirfd, out->name, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
		    created.st_ino == current.st_ino && created.st_dev == current.st_dev) {
			if (!discard && !saved &&
			    renameat2(out->dirfd, out->name, out->dirfd, out->target,
				      RENAME_NOREPLACE) < 0)
				saved = errno;
			else if (!discard && !saved) {
				published = true;
				if (fsync(out->dirfd) < 0)
					saved = errno;
			}
			if ((discard || saved) && unlinkat(out->dirfd, out->name, 0) < 0 && !saved)
				saved = errno;
			if (published && saved)
				(void)unlinkat(out->dirfd, out->target, 0);
		} else if (!saved) {
			saved = EIO;
		}
	}
	if (out->dirfd >= 0 && close(out->dirfd) < 0 && !saved)
		saved = errno;
	free(out->name);
	free(out->target);
	*out = (bugreport_output){.fd = -1, .dirfd = -1};
	if (saved) {
		errno = saved;
		return -1;
	}
	return 0;
}

int bugreport_create_default_output(char **path, bugreport_output *out, bool archive)
{
	static const char alphabet[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
	char candidate[]="/tmp/bugreport-XXXXXX";
	unsigned char random[6];
	if(!path||!out){errno=EINVAL;return -1;}
	*path=NULL;
	for(unsigned attempt=0;attempt<128;attempt++){
		if(getentropy(random,sizeof(random))<0)return -1;
		for(size_t index=0;index<sizeof(random);index++)
			candidate[sizeof(candidate)-sizeof(random)-1+index]=alphabet[random[index]%(sizeof(alphabet)-1)];
		if (open_path(candidate, out, archive) < 0) {
			if(errno==EEXIST)continue;
			return -1;
		}
		if((*path=strdup(candidate)))return out->fd;
		bugreport_close_output(out,true);
		errno=ENOMEM;
		return -1;
	}
	errno=EEXIST;
	return -1;
}

int bugreport_open_output_legacy(const char *path)
{
	char *copy,*name;
	int dirfd,fd=-1,saved;
	if((dirfd=bugreport_open_parent(path,&copy,&name))<0)return -1;
	fd=openat(dirfd,name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
	if(fd>=0&&fchmod(fd,0600)<0){
		saved=errno;
		unlinkat(dirfd,name,0);
		close(fd);
		fd=-1;
		errno=saved;
	}
	close(dirfd);
	free(copy);
	return fd;
}

int bugreport_unlink_output_legacy(const char *path)
{
	char *copy,*name;
	int dirfd,result;
	if((dirfd=bugreport_open_parent(path,&copy,&name))<0)return -1;
	result=unlinkat(dirfd,name,0);
	close(dirfd);
	free(copy);
	return result;
}

int bugreport_create_default_output_legacy(char **path)
{
	char name[]="/tmp/bugreport-XXXXXX";
	int fd,saved;
	if(!path){errno=EINVAL;return -1;}
	*path=NULL;
	if((fd=mkostemp(name,O_CLOEXEC))<0)return -1;
	if(fchmod(fd,0600)<0){
		saved=errno;
		close(fd);
		unlink(name);
		errno=saved;
		return -1;
	}
	if(!(*path=strdup(name))){
		saved=errno;
		close(fd);
		unlink(name);
		errno=saved;
		return -1;
	}
	return fd;
}
