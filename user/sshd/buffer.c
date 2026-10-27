/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<errno.h>
#include<poll.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<sys/socket.h>
#include<time.h>
#include<unistd.h>

sshbuf ssh_view(const void*data,size_t len){
	return (sshbuf){.d=(void*)data,.len=len,.cap=len};
}

void ssh_free(sshbuf*b){
	if(b->owned){explicit_bzero(b->d,b->cap);free(b->d);}
	*b=(sshbuf){0};
}

void ssh_reset(sshbuf*b){
	if(b->owned)explicit_bzero(b->d,b->len);
	b->len=b->pos=0;b->bad=false;
}

void ssh_put(sshbuf*b,const void*data,size_t len){
	size_t limit=b->limit?b->limit:SSH_MAX;
	if(b->bad||b->len>limit||len>limit-b->len){b->bad=true;return;}
	if(b->len+len>b->cap){
		size_t cap=b->cap>limit/2?limit:b->cap*2;
		if(cap<b->len+len)cap=b->len+len;
		if(cap<256)cap=limit<256?limit:256;
		if(!b->owned&&b->d){b->bad=true;return;}
		uint8_t*p=realloc(b->d,cap);
		if(!p){b->bad=true;return;}
		b->d=p;b->cap=cap;b->owned=true;
	}
	if(len)memcpy(b->d+b->len,data,len);
	b->len+=len;
}

uint32_t ssh_load32(const uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

void ssh_store32(uint8_t*p,uint32_t n){
	for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(n>>(24-i*8));
}

void ssh_u8(sshbuf*b,unsigned n){uint8_t v=n;ssh_put(b,&v,1);}
void ssh_u32(sshbuf*b,uint32_t n){uint8_t v[4];ssh_store32(v,n);ssh_put(b,v,4);}
void ssh_u64(sshbuf*b,uint64_t n){ssh_u32(b,n>>32);ssh_u32(b,n);}
void ssh_string(sshbuf*b,const void*data,size_t len){ssh_u32(b,len);ssh_put(b,data,len);}
void ssh_text(sshbuf*b,const char*s){ssh_string(b,s,strlen(s));}

unsigned ssh_get8(sshbuf*b){
	if(b->bad||b->pos>=b->len){b->bad=true;return 0;}
	return b->d[b->pos++];
}

uint32_t ssh_get32(sshbuf*b){
	if(b->bad||b->len-b->pos<4){b->bad=true;return 0;}
	uint32_t n=ssh_load32(b->d+b->pos);b->pos+=4;return n;
}

uint64_t ssh_get64(sshbuf*b){uint64_t n=ssh_get32(b);return n<<32|ssh_get32(b);}

sshbuf ssh_getstring(sshbuf*b){
	uint32_t n=ssh_get32(b);
	if(b->bad||n>b->len-b->pos){b->bad=true;return (sshbuf){.bad=true};}
	sshbuf v=ssh_view(b->d+b->pos,n);b->pos+=n;return v;
}

bool ssh_equal(sshbuf b,const char*s){return !b.bad&&b.len==strlen(s)&&!memcmp(b.d,s,b.len);}

bool ssh_equal_bytes(const void*a,const void*b,size_t size){
	const uint8_t*x=a,*y=b;
	volatile uint8_t diff=0;
	for(size_t i=0;i<size;i++)diff|=x[i]^y[i];
	return !diff;
}

bool ssh_copy(sshbuf b,char*out,size_t size){
	if(b.bad||b.len>=size||memchr(b.d,0,b.len))return false;
	memcpy(out,b.d,b.len);out[b.len]=0;return true;
}

bool ssh_done(const sshbuf*b){return !b->bad&&b->pos==b->len;}

int ssh_random(void*unused,unsigned char*out,size_t size){
	(void)unused;
	while(size){
		ssize_t n=getrandom(out,size,0);
		if(n<0&&errno==EINTR)continue;
		if(n<=0)return -1;
		out+=n;size-=n;
	}
	return 0;
}

int ssh_io(int fd,void*data,size_t size,bool output){
	uint8_t*p=data;
	while(size){
		ssize_t n=output?write(fd,p,size):read(fd,p,size);
		if(n<0&&errno==EINTR)continue;
		if(n<=0)return -1;
		p+=n;size-=n;
	}
	return 0;
}

int64_t ssh_now(void){
	struct timespec t;
	if(clock_gettime(CLOCK_MONOTONIC,&t)<0)return -1;
	return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}

int ssh_network(sshconn*c,void*data,size_t size,bool output){
	uint8_t*p=data;
	int64_t limit=c->deadline?c->deadline:ssh_now()+(output?30000:300000);
	while(size){
		int64_t remaining=limit-ssh_now();
		if(remaining<=0){errno=ETIMEDOUT;return -1;}
		struct pollfd fd={.fd=c->fd,.events=output?POLLOUT:POLLIN};
		int ready=poll(&fd,1,remaining>300000?300000:remaining);
		if(ready<0&&errno==EINTR)continue;
		if(ready<=0)return -1;
		ssize_t n=output?send(c->fd,p,size,MSG_DONTWAIT):recv(c->fd,p,size,MSG_DONTWAIT);
		if(n<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(n<=0)return -1;
		p+=n;size-=n;
	}
	return 0;
}
