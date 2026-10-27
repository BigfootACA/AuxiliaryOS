/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdio.h>
#include<stdarg.h>
#include<string.h>

static int copied(const char*text,const char*format,...){
	va_list arguments;
	int first,second;
	va_start(arguments,format);
	first=vsscanf(text,format,arguments);
	second=vsscanf(text,format,arguments);
	va_end(arguments);
	return first==second?first:-1;
}

int main(void){
	int a=0,n=0,b=0,c=0,d=0,e=0,f=0,g=0;
	unsigned u=0;
	long l=0;
	double value=0;
	char word[16],ch=0;
	if(sscanf("-12 abc 42 123456 1.25!","%d %s %u %ld %lf%n%c",
		&a,word,&u,&l,&value,&n,&ch)!=6)return 1;
	if(a!=-12||strcmp(word,"abc")||u!=42||l!=123456||value!=1.25||n!=22||ch!='!')return 2;
	if(sscanf("1 2 3 4 5 6 7","%d %d %d %d %d %d %d",&a,&b,&c,&d,&e,&f,&g)!=7)return 3;
	if(a!=1||b!=2||c!=3||d!=4||e!=5||f!=6||g!=7)return 4;
	if(sscanf("99 12345","%*d %3u%n",&u,&n)!=1||u!=123||n!=6)return 5;
	if(copied("17 x","%d %c",&a,&ch)!=2||a!=17||ch!='x')return 6;
	puts("libc scan ABI: passed");
	return 0;
}
