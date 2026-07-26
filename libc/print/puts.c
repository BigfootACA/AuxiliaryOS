#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdio.h>

weak_func int puts(const char*str){
	int ret=0;
	if(unlikely(!str))return -1;
	ret+=put(str);
	ret+=putchar('\n');
	return ret;
}