/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

typedef struct sftp_handle{
	int fd;
	uint32_t cookie;
	bool directory;
}sftp_handle;

typedef struct sftp_path{
	int dir;
	char name[2048];
}sftp_path;

typedef struct sftp{
	unsigned version;
	sftp_handle handles[64];
	char path[2048],other[2048];
	uint8_t data[32768];
	sftp_path first,second;
	int root;
	bool secure;
}sftp;

typedef struct sftp_attrs{
	uint32_t flags,mode,uid,gid,atime,mtime;
	uint64_t size;
}sftp_attrs;

static sftp_attrs getattrs(sshbuf*b){
	sftp_attrs a={.flags=ssh_get32(b)};
	if(a.flags&1)a.size=ssh_get64(b);
	if(a.flags&2){a.uid=ssh_get32(b);a.gid=ssh_get32(b);}
	if(a.flags&4)a.mode=ssh_get32(b);
	if(a.flags&8){a.atime=ssh_get32(b);a.mtime=ssh_get32(b);}
	if(a.flags&~15U)b->bad=true;
	return a;
}

static void attrs(sshbuf*b,const struct stat*st){
	ssh_u32(b,15);ssh_u64(b,st->st_size);ssh_u32(b,st->st_uid);ssh_u32(b,st->st_gid);
	ssh_u32(b,st->st_mode);ssh_u32(b,st->st_atime);ssh_u32(b,st->st_mtime);
}

static unsigned status_code(void){
	if(errno==ENOENT||errno==ENOTDIR)return 2;
	if(errno==EACCES||errno==EPERM)return 3;
	return 4;
}

static void status(sftp*s,sshbuf*b,uint32_t id,unsigned code){
	static const char*messages[]={"OK","EOF","No such file","Permission denied","Failure"};
	ssh_reset(b);ssh_u8(b,101);ssh_u32(b,id);ssh_u32(b,code);
	if(s->version>=3){ssh_text(b,code<5?messages[code]:"Unsupported operation");ssh_text(b,"");}
}

static sftp_handle*handle(sftp*s,sshbuf*b){
	sshbuf v=ssh_getstring(b);
	if(v.bad||v.len!=8)return NULL;
	uint32_t index=ssh_get32(&v),cookie=ssh_get32(&v);
	if(index>=64||s->handles[index].fd<0||cookie!=s->handles[index].cookie)return NULL;
	return &s->handles[index];
}

static bool path(sshbuf*b,char*out,size_t size){
	return ssh_copy(ssh_getstring(b),out,size)&&out[0];
}

static void release(sftp_path*p){
	if(p->dir>=0)close(p->dir);
	p->dir=-1;
}

static int resolve(sftp*s,const char*name,sftp_path*p){
	p->dir=-1;
	if(!s->secure){
		if(strlen(name)>=sizeof(p->name)){errno=ENAMETOOLONG;return -1;}
		strcpy(p->name,name);p->dir=AT_FDCWD;return 0;
	}
	char text[2048];
	size_t size=strlen(name);
	if(size>=sizeof(text)){errno=ENAMETOOLONG;return -1;}
	memcpy(text,name,size+1);
	while(size>1&&text[size-1]=='/')text[--size]=0;
	int fd=openat(s->root,".",O_PATH|O_DIRECTORY|O_CLOEXEC);
	if(fd<0)return -1;
	char*at=text;
	while(*at=='/')at++;
	if(!*at){p->dir=fd;strcpy(p->name,".");return 0;}
	for(;;){
		char*component=at,*slash=strchr(at,'/'),*next=slash;
		while(next&&*next=='/')next++;
		if(slash)*slash=0;
		bool last=!next||!*next;
		if(!strcmp(component,"..")){errno=EACCES;goto fail;}
		if(strcmp(component,".")){
			if(last){
				if(strlen(component)>=sizeof(p->name)){errno=ENAMETOOLONG;goto fail;}
				strcpy(p->name,component);
				break;
			}
			int child=openat(fd,component,O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
			if(child<0)goto fail;
			close(fd);fd=child;
		}else if(last){
			strcpy(p->name,".");
			break;
		}
		at=next;
	}
	p->dir=fd;return 0;
fail:
	close(fd);return -1;
}

static int realpath_secure(const char*name,char*out,size_t size){
	char text[2048];
	size_t used=1;
	if(strlen(name)>=sizeof(text)||size<2){errno=ENAMETOOLONG;return -1;}
	strcpy(text,name);
	out[0]='/';out[1]=0;
	char*at=text;
	while(*at){
		while(*at=='/')at++;
		if(!*at)break;
		char*component=at,*slash=strchr(at,'/');
		if(slash)*slash=0;
		if(!strcmp(component,"..")){errno=EACCES;return -1;}
		if(strcmp(component,".")){
			if(used>1){if(used+1>=size){errno=ENAMETOOLONG;return -1;}out[used++]='/';}
			size_t length=strlen(component);
			if(length>=size-used){errno=ENAMETOOLONG;return -1;}
			memcpy(out+used,component,length+1);used+=length;
		}
		at=slash?slash+1:at+strlen(at);
	}
	return 0;
}

static int canonical(const char*name,char*out,size_t size){
	char*pending=malloc(4096),*joined=malloc(4096);
	int r=-1;
	unsigned links=0;
	if(!pending||!joined)goto done;
	if(name[0]=='/')strcpy(out,"/");
	else if(!getcwd(out,size))goto done;
	if(strlen(name)>=4096)goto done;
	strcpy(pending,name);
	while(*pending){
		char*component=pending;
		while(*component=='/')component++;
		if(!*component)break;
		char*slash=strchr(component,'/');
		if(slash)*slash++=0;
		if(!strcmp(component,"..")){
			char*end=strrchr(out,'/');
			if(end==out)out[1]=0;
			else if(end)*end=0;
		}else if(strcmp(component,".")){
			size_t before=strlen(out);
			if(before+strlen(component)+2>size)goto done;
			if(before>1)strcat(out,"/");
			strcat(out,component);
			struct stat st;
			if(lstat(out,&st)<0)goto done;
			if(S_ISLNK(st.st_mode)){
				ssize_t n=readlink(out,joined,4095);
				if(n<=0||n>=4095||++links>40)goto done;
				joined[n]=0;
				if(slash&&*slash){
					if(n+strlen(slash)+2>=4096)goto done;
					strcat(joined,"/");strcat(joined,slash);
				}
				if(joined[0]=='/')strcpy(out,"/");
				else out[before]=0;
				strcpy(pending,joined);continue;
			}
		}
		if(!slash)break;
		memmove(pending,slash,strlen(slash)+1);
	}
	r=0;
done:
	free(pending);free(joined);return r;
}

static int setattrs(int fd,const sftp_attrs*a){
	if(a->flags&(2|8)){errno=ENOSYS;return -1;}
	if((a->flags&1)&&(a->size>INT64_MAX||ftruncate(fd,a->size)<0))return -1;
	if((a->flags&4)&&fchmod(fd,a->mode&0777)<0)return -1;
	return 0;
}

static int request(sftp*s,sshbuf*b,sshbuf*reply){
	unsigned type=ssh_get8(b);
	sftp_handle*h=NULL;
	sftp_path*first=&s->first,*second=&s->second;
	struct stat st;
	int result=-1;
	unsigned code=4;
	if(type==1){
		unsigned version=ssh_get32(b);
		if(version<2){fprintf(stderr,"sshd: SFTP requires version 2 or later\n");return -1;}
		while(b->pos<b->len&&!b->bad){ssh_getstring(b);ssh_getstring(b);}
		if(!ssh_done(b))return -1;
		s->version=version<3?version:3;
		ssh_u8(reply,2);ssh_u32(reply,s->version);
		if(s->version>=3){
			ssh_text(reply,"posix-rename@openssh.com");ssh_text(reply,"1");
			ssh_text(reply,"fsync@openssh.com");ssh_text(reply,"1");
		}
		return 0;
	}
	uint32_t id=ssh_get32(b);
	if(b->bad)return -1;
	if(s->version<3&&(type==19||type==20||type==200)){code=8;goto done;}
	if(type==3||type==11){
		if(!path(b,s->path,sizeof(s->path)))return -1;
		unsigned pflags=type==3?ssh_get32(b):0;
		sftp_attrs a=type==3?getattrs(b):(sftp_attrs){0};
		if(!ssh_done(b))return -1;
		if((pflags&~63U)||(!(pflags&3)&&type==3))goto done;
		unsigned index;
		for(index=0;index<64;index++)if(s->handles[index].fd<0)break;
		if(index==64)goto done;
		if(resolve(s,s->path,first)){code=status_code();goto done;}
		int flags=type==11?O_RDONLY|O_DIRECTORY:(pflags&2?(pflags&1?O_RDWR:O_WRONLY):O_RDONLY);
		if(pflags&4)flags|=O_APPEND;
		if(pflags&8)flags|=O_CREAT;
		if(pflags&16)flags|=O_TRUNC;
		if(pflags&32)flags|=O_EXCL;
		int fd=openat(first->dir,first->name,flags|O_CLOEXEC|O_NONBLOCK|(s->secure?O_NOFOLLOW:0),
			a.flags&4?a.mode&0777:0666);
		if(fd<0){code=status_code();goto done;}
		if(fstat(fd,&st)<0||!(type==11?S_ISDIR(st.st_mode):S_ISREG(st.st_mode))){close(fd);goto done;}
		h=&s->handles[index];h->fd=fd;h->directory=type==11;
		if(ssh_random(NULL,(void*)&h->cookie,4)){close(fd);h->fd=-1;goto done;}
		ssh_u8(reply,102);ssh_u32(reply,id);ssh_u32(reply,8);ssh_u32(reply,index);ssh_u32(reply,h->cookie);
		goto reply_done;
	}
	if(type==4||type==5||type==6||type==8||type==10||type==12){
		if(!(h=handle(s,b)))goto done;
		if(type==4){
			if(!ssh_done(b))return -1;
			result=close(h->fd);h->fd=-1;
		}else if(type==5){
			uint64_t off=ssh_get64(b);
			uint32_t size=ssh_get32(b);
			if(!ssh_done(b)||h->directory||off>INT64_MAX||!size)return -1;
			if(size>sizeof(s->data))size=sizeof(s->data);
			if(lseek(h->fd,off,SEEK_SET)<0)goto done;
			ssize_t n=read(h->fd,s->data,size);
			if(!n){code=1;goto done;}
			if(n<0)goto done;
			ssh_u8(reply,103);ssh_u32(reply,id);ssh_string(reply,s->data,n);goto reply_done;
		}else if(type==6){
			uint64_t off=ssh_get64(b);
			sshbuf data=ssh_getstring(b);
			if(!ssh_done(b)||h->directory||off>INT64_MAX||data.len>SSH_MAX-64)return -1;
			if(lseek(h->fd,off,SEEK_SET)<0)goto done;
			result=ssh_io(h->fd,data.d,data.len,true);
		}else if(type==8){
			if(!ssh_done(b))return -1;
			if(fstat(h->fd,&st)<0)goto done;
			ssh_u8(reply,105);ssh_u32(reply,id);attrs(reply,&st);goto reply_done;
		}else if(type==10){
			sftp_attrs a=getattrs(b);
			if(!ssh_done(b))return -1;
			result=setattrs(h->fd,&a);
		}else{
			if(!ssh_done(b)||!h->directory)return -1;
			ssize_t n=getdents64(h->fd,s->data,sizeof(s->data));
			if(n==0){code=1;goto done;}
			if(n<0)goto done;
			ssh_u8(reply,104);ssh_u32(reply,id);ssh_u32(reply,0);
			unsigned count=0;
			for(size_t at=0;at<(size_t)n;){
				struct linux_dirent64*d=(void*)(s->data+at);
				if(n-at<20||d->reclen<20||d->reclen>n-at||!memchr(d->name,0,d->reclen-19))return -1;
				at+=d->reclen;
				if(fstatat(h->fd,d->name,&st,AT_SYMLINK_NOFOLLOW)<0)continue;
				ssh_text(reply,d->name);ssh_text(reply,d->name);attrs(reply,&st);count++;
			}
			if(!count){status(s,reply,id,1);goto reply_done;}
			ssh_store32(reply->d+5,count);goto reply_done;
		}
	}else if(type==7||type==9||type==13||type==14||type==15||type==16||type==17||type==18||type==19||type==20){
		if(!path(b,s->path,sizeof(s->path)))return -1;
		sftp_attrs a={0};
		if(type==9||type==14)a=getattrs(b);
		if((type==18||type==20)&&!path(b,s->other,sizeof(s->other)))return -1;
		if(!ssh_done(b))return -1;
		if(resolve(s,s->path,first)){code=status_code();goto done;}
		if((type==18||type==20)&&resolve(s,s->other,second)){code=status_code();goto done;}
		switch(type){
		case 7:case 17:
			if(fstatat(first->dir,first->name,&st,type==17&&!s->secure?0:AT_SYMLINK_NOFOLLOW)<0){
				code=status_code();goto done;
			}
			ssh_u8(reply,105);ssh_u32(reply,id);attrs(reply,&st);goto reply_done;
		case 9:{
			if(a.flags&(2|8))goto done;
			if(a.flags&1){
				int fd=openat(first->dir,first->name,O_WRONLY|O_CLOEXEC|O_NONBLOCK|(s->secure?O_NOFOLLOW:0));
				if(fd<0)goto done;
				sftp_attrs size=a;size.flags=1;
				result=setattrs(fd,&size);close(fd);
				if(result)goto done;
			}
			result=a.flags&4?fchmodat(first->dir,first->name,a.mode&0777,
				s->secure?AT_SYMLINK_NOFOLLOW:0):0;break;
		}
		case 13:result=unlinkat(first->dir,first->name,0);break;
		case 14:result=mkdirat(first->dir,first->name,a.flags&4?a.mode&0777:0777);break;
		case 15:result=unlinkat(first->dir,first->name,AT_REMOVEDIR);break;
		case 16:
			if(s->secure){if(realpath_secure(s->path,s->other,sizeof(s->other))){code=status_code();goto done;}}
			else if(canonical(s->path,s->other,sizeof(s->other))<0){code=status_code();goto done;}
			if(s->secure?resolve(s,s->other,second):0)goto done;
			if(fstatat(s->secure?second->dir:AT_FDCWD,s->secure?second->name:s->other,&st,AT_SYMLINK_NOFOLLOW)<0)goto done;
			ssh_u8(reply,104);ssh_u32(reply,id);ssh_u32(reply,1);
			ssh_text(reply,s->other);ssh_text(reply,s->other);attrs(reply,&st);goto reply_done;
		case 18:
			if(fstatat(second->dir,second->name,&st,AT_SYMLINK_NOFOLLOW)==0){errno=EEXIST;break;}
			if(errno!=ENOENT)break;
			result=renameat(first->dir,first->name,second->dir,second->name);break;
		case 19:{
			ssize_t n=readlinkat(first->dir,first->name,s->other,sizeof(s->other)-1);
			if(n<0)goto done;
			ssh_u8(reply,104);ssh_u32(reply,id);ssh_u32(reply,1);
			ssh_string(reply,s->other,n);ssh_string(reply,s->other,n);ssh_u32(reply,0);goto reply_done;
		}
		case 20:result=symlinkat(s->path,second->dir,second->name);break;
		}
	}else if(type==200){
		sshbuf extension=ssh_getstring(b);
		if(ssh_equal(extension,"posix-rename@openssh.com")){
			if(!path(b,s->path,sizeof(s->path))||!path(b,s->other,sizeof(s->other))||!ssh_done(b))return -1;
			if(resolve(s,s->path,first)||resolve(s,s->other,second)){code=status_code();goto done;}
			result=renameat(first->dir,first->name,second->dir,second->name);
		}else if(ssh_equal(extension,"fsync@openssh.com")){
			h=handle(s,b);
			if(!h||!ssh_done(b))return -1;
			result=fsync(h->fd);
		}else code=8;
	}else code=8;
done:
	release(first);release(second);
	status(s,reply,id,result==0?0:code);return 0;
reply_done:
	release(first);release(second);return 0;
}

int ssh_sftp(int root){
	sftp*s=calloc(1,sizeof(*s));
	sshbuf packet={0},reply={0};
	uint8_t head[4];
	bool initialized=false;
	int r=1;
	if(!s)return 1;
	s->root=root;s->secure=root>=0;
	s->first.dir=s->second.dir=-1;
	for(unsigned i=0;i<64;i++)s->handles[i].fd=-1;
	while(!ssh_io(0,head,4,false)){
		uint32_t size=ssh_load32(head);
		if(size<5||size>SSH_MAX-32)break;
		ssh_reset(&packet);ssh_reset(&reply);
		uint8_t*data=malloc(size);
		if(!data)break;
		if(ssh_io(0,data,size,false)){free(data);break;}
		ssh_put(&packet,data,size);free(data);
		if(packet.bad||(!initialized&&packet.d[0]!=1)||(initialized&&packet.d[0]==1)||
			request(s,&packet,&reply)||reply.bad)break;
		initialized=true;ssh_store32(head,reply.len);
		if(ssh_io(1,head,4,true)||ssh_io(1,reply.d,reply.len,true))break;
		r=0;
	}
	for(unsigned i=0;i<64;i++)if(s->handles[i].fd>=0)close(s->handles[i].fd);
	if(root>=0)close(root);
	ssh_free(&packet);ssh_free(&reply);free(s);return r;
}
