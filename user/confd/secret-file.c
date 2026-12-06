/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"secret-crypto.h"
#include<errno.h>
#include<stdint.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<sys/stat.h>
#include<unistd.h>

static int parent(const char*path,char**storage,char**name){
	char*p,*next;
	struct stat st;
	int fd,newfd,saved;
	if(!path||path[0]!='/'||strlen(path)>4095){errno=EINVAL;return -1;}
	if(!(*storage=strdup(path)))return -1;
	if((fd=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)goto fail;
	p=*storage+1;
	for(;;){
		next=strchr(p,'/');
		if(next)*next=0;
		if(!*p||!strcmp(p,".")||!strcmp(p,"..")){errno=EINVAL;goto close_fail;}
		if(!next)break;
		newfd=openat(fd,p,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(newfd<0)goto close_fail;
		close(fd);fd=newfd;p=next+1;
	}
	if(fstat(fd,&st)<0)goto close_fail;
	if(st.st_uid||(st.st_mode&0777)!=0700){errno=EACCES;goto close_fail;}
	*name=p;return fd;
close_fail:
	saved=errno;close(fd);errno=saved;
fail:
	saved=errno;free(*storage);*storage=NULL;errno=saved;return -1;
}

static int transfer(int fd,void*buffer,size_t size,bool writing){
	unsigned char*p=buffer;
	while(size){
		ssize_t n=writing?write(fd,p,size):read(fd,p,size);
		if(n<0&&errno==EINTR)continue;
		if(n<=0){if(!n)errno=EIO;return -1;}
		p+=n;size-=n;
	}
	return 0;
}

static int private_file(int dir,const char*name,size_t maximum,struct stat*st){
	int fd=openat(dir,name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC),saved;
	if(fd<0)return -1;
	if(fstat(fd,st)<0)goto fail;
	if(!S_ISREG(st->st_mode)||st->st_uid||(st->st_mode&0777)!=0600||st->st_nlink!=1){errno=EACCES;goto fail;}
	if(st->st_size<0||(uint64_t)st->st_size>maximum){errno=EBADMSG;goto fail;}
	return fd;
fail:
	saved=errno;close(fd);errno=saved;return -1;
}

int confd_secret_key(const char*path,unsigned char key[32],bool create){
	char*storage=NULL,*name;
	struct stat st;
	int dir=-1,fd=-1,r=-1,saved;
	if((dir=parent(path,&storage,&name))<0)goto done;
	if(create){
		if(getentropy(key,32)<0)goto done;
		if((fd=openat(dir,name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600))<0)goto done;
		if(transfer(fd,key,32,true)<0||fsync(fd)<0||fsync(dir)<0)goto done;
	}else{
		if((fd=private_file(dir,name,32,&st))<0)goto done;
		if(st.st_size!=32){errno=EBADMSG;goto done;}
		if(transfer(fd,key,32,false)<0)goto done;
	}
	r=0;
done:
	saved=errno;
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	free(storage);
	if(r<0)explicit_bzero(key,32);
	errno=saved;return r;
}

int confd_private_read(const char*path,size_t maximum,void**data,size_t*size){
	char*storage=NULL,*name;
	struct stat st;
	int dir=-1,fd=-1,r=-1,saved;
	*data=NULL;*size=0;
	if((dir=parent(path,&storage,&name))<0||(fd=private_file(dir,name,maximum,&st))<0)goto done;
	*size=st.st_size;
	if(!(*data=malloc(*size?:1)))goto done;
	r=transfer(fd,*data,*size,false);
done:
	saved=errno;
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	free(storage);
	if(r<0){if(*data)explicit_bzero(*data,*size);free(*data);*data=NULL;*size=0;}
	errno=saved;return r;
}

int confd_secret_read(const char*path,void**data,size_t*size){
	return confd_private_read(path,SECRET_MAX_STORE+48,data,size);
}

int confd_private_remove(const char*path){
	char*storage=NULL,*name;
	int dir=parent(path,&storage,&name),result=-1,saved;
	if(dir<0)return -1;
	if(unlinkat(dir,name,0)==0||errno==ENOENT)result=fsync(dir);
	saved=errno;close(dir);free(storage);errno=saved;
	return result;
}

int confd_secret_write(const char*path,const void*data,size_t size,bool create){
	char*storage=NULL,*name,temp[40]={0};
	unsigned char random[12];
	struct stat st;
	int dir=-1,fd=-1,r=-1,saved;
	if((dir=parent(path,&storage,&name))<0)goto done;
	if(create){
		if(fstatat(dir,name,&st,AT_SYMLINK_NOFOLLOW)==0){errno=EEXIST;goto done;}
		if(errno!=ENOENT)goto done;
	}
	if(getentropy(random,sizeof(random))<0)goto done;
	strlcpy(temp,".secret-",sizeof(temp));
	for(unsigned i=0;i<sizeof(random);i++)snprintf(temp+8+i*2,3,"%02x",random[i]);
	if((fd=openat(dir,temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600))<0)goto done;
	if(transfer(fd,(void*)data,size,true)<0||fsync(fd)<0||renameat(dir,temp,dir,name)<0)goto done;
	temp[0]=0;
	if(fsync(dir)<0)goto done;
	r=0;
done:
	saved=errno;
	if(fd>=0)close(fd);
	if(dir>=0){if(fd>=0&&temp[0])unlinkat(dir,temp,0);close(dir);}
	free(storage);explicit_bzero(random,sizeof(random));errno=saved;return r;
}
