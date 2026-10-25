/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<crypt.h>
#include<errno.h>
#include<linux/if_alg.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdbool.h>
#include<sys/socket.h>
#include<unistd.h>

typedef struct crypt_hash{
	int fd,error;
}crypt_hash;

static crypt_hash begin(int transform){
	crypt_hash h={.fd=accept4(transform,NULL,NULL,SOCK_CLOEXEC)};
	if(h.fd<0)h.error=errno;
	return h;
}

static void update(crypt_hash*h,const void*data,size_t size){
	if(!h->error&&size&&send(h->fd,data,size,MSG_MORE)!=(ssize_t)size)h->error=errno?:EIO;
}

static int finish(crypt_hash*h,unsigned char out[64]){
	if(!h->error&&send(h->fd,NULL,0,0)<0)h->error=errno;
	if(!h->error&&recv(h->fd,out,64,0)!=64)h->error=errno?:EIO;
	if(h->fd>=0)close(h->fd);
	if(h->error){errno=h->error;return -1;}
	return 0;
}

static char*encode(char*out,unsigned a,unsigned b,unsigned c,unsigned n){
	static const char digits[]="./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
	unsigned v=(a<<16)|(b<<8)|c;
	while(n--){*out++=digits[v&63];v>>=6;}
	return out;
}

char*crypt_r(const char*password,const char*setting,struct crypt_data*data){
	struct sockaddr_alg address={.salg_family=AF_ALG,.salg_type="hash",.salg_name="sha512"};
	unsigned char a[64],b[64],p[256],s[16];
	crypt_hash h;
	const char*salt;
	char*end,*out;
	size_t plen,slen;
	unsigned long rounds=5000;
	bool custom=false;
	int fd=-1,saved;
	char*result=NULL;
	if(!password||!setting||!data){errno=EINVAL;return NULL;}
	explicit_bzero(data,sizeof(*data));
	plen=strnlen(password,257);
	if(plen>256||strncmp(setting,"$6$",3)){errno=EINVAL;return NULL;}
	salt=setting+3;
	if(!strncmp(salt,"rounds=",7)){
		errno=0;rounds=strtoul(salt+7,&end,10);
		if(errno||end==salt+7||*end!='$'||rounds<1000||rounds>100000){errno=EINVAL;return NULL;}
		salt=end+1;custom=true;
	}
	slen=strcspn(salt,"$");
	if(!slen||slen>16){errno=EINVAL;return NULL;}
	for(size_t i=0;i<slen;i++)if(!strchr("./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz",salt[i])){
		errno=EINVAL;return NULL;
	}
	if((fd=socket(AF_ALG,SOCK_SEQPACKET|SOCK_CLOEXEC,0))<0)goto done;
	if(bind(fd,(struct sockaddr*)&address,sizeof(address))<0)goto done;
	h=begin(fd);update(&h,password,plen);update(&h,salt,slen);update(&h,password,plen);
	if(finish(&h,b)<0)goto done;
	h=begin(fd);update(&h,password,plen);update(&h,salt,slen);
	for(size_t n=plen;n;n=n>64?n-64:0)update(&h,b,n>64?64:n);
	for(size_t n=plen;n;n>>=1)update(&h,n&1?(const void*)b:password,n&1?64:plen);
	if(finish(&h,a)<0)goto done;
	h=begin(fd);
	for(size_t n=0;n<plen;n++)update(&h,password,plen);
	if(finish(&h,b)<0)goto done;
	for(size_t n=0;n<plen;n++)p[n]=b[n%64];
	h=begin(fd);
	for(unsigned n=0;n<16U+a[0];n++)update(&h,salt,slen);
	if(finish(&h,b)<0)goto done;
	memcpy(s,b,slen);
	for(unsigned long n=0;n<rounds;n++){
		h=begin(fd);
		update(&h,n&1?p:a,n&1?plen:64);
		if(n%3)update(&h,s,slen);
		if(n%7)update(&h,p,plen);
		update(&h,n&1?a:p,n&1?64:plen);
		if(finish(&h,a)<0)goto done;
	}
	out=data->output;
	if(custom)out+=snprintf(out,sizeof(data->output),"$6$rounds=%lu$",rounds);
	else{memcpy(out,"$6$",3);out+=3;}
	memcpy(out,salt,slen);out+=slen;*out++='$';
	for(unsigned n=0;n<21;n++){
		unsigned x=(n*22)%63;
		out=encode(out,a[x],a[(x+21)%63],a[(x+42)%63],4);
	}
	out=encode(out,0,0,a[63],2);*out=0;
	result=data->output;
done:
	saved=errno;
	if(fd>=0)close(fd);
	explicit_bzero(a,sizeof(a));explicit_bzero(b,sizeof(b));
	explicit_bzero(p,sizeof(p));explicit_bzero(s,sizeof(s));
	if(!result)explicit_bzero(data,sizeof(*data));
	errno=saved;return result;
}
