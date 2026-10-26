/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/module.h>

static int initialize(void){
	void*(*set)(void*,int,size_t)=memset;
	void*(*move)(void*,const void*,size_t)=memmove;
	int(*compare)(const void*,const void*,size_t)=memcmp;
	size_t(*length)(const char*)=strlen;
	int(*match)(const char*,const char*)=strcmp;
	ssize_t(*format)(char*,size_t,const char*,...)=snprintf;
	void*(*allocate)(size_t)=malloc;
	void(*release)(void*)=free;
	char first[8]="abc",second[8];
	if(!set||!move||!compare||!length||!match||!format||!allocate||!release)return EINVAL;
	set(second,0,sizeof(second));
	move(second,first,4);
	if(compare(first,second,4)||length(first)!=3||match(first,second))return EINVAL;
	char*buffer=allocate(8);
	if(!buffer)return ENOMEM;
	int r=format(buffer,8,"%s","ok")==2?0:EINVAL;
	release(buffer);
	return r;
}
static int finish(void){return 0;}

module_init(initialize);
module_exit(finish);
MODULE_LICENSE("GPL");
