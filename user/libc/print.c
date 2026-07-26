#include<stdio.h>
#include<stdlib.h>

weak_func int put(const char*str){
	(void)str;
	abort();
}

weak_func int putchar(char ch){
	(void)ch;
	abort();
}