/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Minimal freestanding dynamic linker entry and helpers. */

#include"ldso.h"

intn_t ldso_syscall(intn_t no,intn_t a0,intn_t a1,intn_t a2,intn_t a3,intn_t a4,intn_t a5){
	return syscall(no,a0,a1,a2,a3,a4,a5);
}

void ldso_exit(int code){
	ldso_syscall(SYS_exit_group,code,0,0,0,0,0);
	ldso_syscall(SYS_exit,code,0,0,0,0,0);
	for(;;){}
}

void ldso_write_err(const char*msg){
	size_t n=0;
	while(msg[n])n++;
	ldso_syscall(SYS_write,2,(intn_t)(uintptr_t)msg,(intn_t)n,0,0,0);
}

void*ldso_memcpy(void*dst,const void*src,size_t n){
	unsigned char*d=dst;
	const unsigned char*s=src;
	while(n--){*d++=*s++;}
	return dst;
}

/* Same body as ldso_memcpy; avoid a GOT trampoline under -fno-plt. */
void*memcpy(void*dst,const void*src,size_t n)__attribute__((alias("ldso_memcpy")));

void*ldso_memset(void*dst,int c,size_t n){
	unsigned char*d=dst;
	while(n--)*d++=(unsigned char)c;
	return dst;
}

/* Same body as ldso_memset; avoid a GOT trampoline under -fno-plt. */
void*memset(void*dst,int c,size_t n)__attribute__((alias("ldso_memset")));

int ldso_strcmp(const char*a,const char*b){
	while(*a&&*a==*b){a++;b++;}
	return (unsigned char)*a-(unsigned char)*b;
}

int ldso_strncmp(const char*a,const char*b,size_t n){
	while(n&&*a&&*a==*b){a++;b++;n--;}
	if(!n)return 0;
	return (unsigned char)*a-(unsigned char)*b;
}

size_t ldso_strlen(const char*s){
	size_t n=0;
	while(s[n])n++;
	return n;
}

void ldso_strcpy(char*dst,const char*src){
	while((*dst++=*src++));
}

void ldso_strlcpy(char*dst,const char*src,size_t size){
	size_t i=0;
	if(!size)return;
	while(i+1<size&&src[i]){dst[i]=src[i];i++;}
	dst[i]=0;
}

const char*ldso_strchr(const char*s,int c){
	for(;*s;s++)if(*s==c)return s;
	return c?NULL:s;
}

const char*ldso_strrchr(const char*s,int c){
	const char*last=NULL;
	for(;*s;s++)if(*s==c)last=s;
	return c?last:(*s==c?s:last);
}

int ldso_starts(const char*s,const char*prefix){
	while(*prefix)if(*s++!=*prefix++)return 0;
	return 1;
}
