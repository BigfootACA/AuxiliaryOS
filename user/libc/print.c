#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<unistd.h>
#include<syscall.h>

/*
 * Output goes through write(2) on stdout, which the kernel routes to its log.
 * These used to be weak stubs that called abort(), so anything that printed
 * died before it produced a byte.
 */
int put(const char*str){
	size_t len;
	if(!str)return 0;
	len=strlen(str);
	if(len==0)return 0;
	return (int)write(STDOUT_FILENO,str,len);
}

int putchar(char ch){
	if(write(STDOUT_FILENO,&ch,1)<0)return -1;
	return (unsigned char)ch;
}
