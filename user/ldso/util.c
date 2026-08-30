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

int ldso_strcmp(const char*a,const char*b){
	while(*a&&*a==*b){a++;b++;}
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
