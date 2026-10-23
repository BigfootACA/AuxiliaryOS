/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<crc.h>
#include<math.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<wchar.h>
#include<sys/auxv.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_bounded_copies(void){
	char buffer[16];
	memset(buffer,'x',sizeof(buffer));
	check(strlcpy(buffer,"hello",3)==5&&!strcmp(buffer,"he"),"strlcpy truncates and still terminates");
	check(strlcpy(buffer,"hi",sizeof(buffer))==2&&!strcmp(buffer,"hi"),"strlcpy copies a short string whole");
	memset(buffer,'x',sizeof(buffer));
	check(strlcpy(buffer,"abc",0)==3&&buffer[0]=='x',"strlcpy into nothing writes nothing");
	memset(buffer,'x',sizeof(buffer));
	char*end=stpncpy(buffer,"ab",6);
	check(end==buffer+2&&!memcmp(buffer,"ab\0\0\0\0x",7),"stpncpy pads to n and points at the first pad");
	end=stpncpy(buffer,"abcdefgh",4);
	check(end==buffer+4&&!memcmp(buffer,"abcd",4)&&buffer[4]==0,"stpncpy stops at n without a terminator");
	strcpy(buffer,"ab");
	check(strncat(buffer,"cdef",2)==buffer&&!strcmp(buffer,"abcd"),"strncat appends at most n and terminates");
	memset(buffer,'x',sizeof(buffer));
	check(memccpy(buffer,"key=value",'=',9)==buffer+4&&!memcmp(buffer,"key=x",5),"memccpy stops after the byte");
	check(!memccpy(buffer,"plain",'=',5)&&!memcmp(buffer,"plain",5),"memccpy without the byte copies n");
}

static void test_search(void){
	static const char text[]="abababcabc";
	check(memmem(text,10,"abc",3)==text+4,"memmem finds the first full match");
	check(memmem(text,10,"abd",3)==NULL,"memmem misses an absent needle");
	check(memmem(text,10,"c",1)==text+6,"memmem with one byte");
	check(memmem(text,3,"abc",3)==NULL,"memmem does not read past the haystack");
	check(memmem(text,10,"",0)==text,"memmem of nothing is the start");
	check(strstr("hello world","o w")==(char*)"hello world"+4||!strcmp(strstr("hello world","o w"),"o world"),
		"strstr finds a match");
	wchar_t wide[4]={1,2,3,4},copy[4]={0};
	check(wmemcpy(copy,wide,4)==copy&&!memcmp(copy,wide,sizeof(wide)),"wmemcpy copies wide characters");
	check(wmemmove(wide+1,wide,3)==wide+1&&wide[1]==1&&wide[3]==3,"wmemmove copies overlapping wide characters");
}

static int compare_int(const void*a,const void*b){
	int x=*(const int*)a,y=*(const int*)b;
	return (x>y)-(x<y);
}

struct keyed{int key,order;};

static int compare_key(const void*a,const void*b){
	return compare_int(&((const struct keyed*)a)->key,&((const struct keyed*)b)->key);
}

static void test_qsort(void){
	enum{COUNT=1000};
	static int values[COUNT];
	static struct keyed keyed[COUNT];
	bool sorted=true,stable=true;
	for(int i=0;i<COUNT;i++)values[i]=(i*7919)%COUNT-COUNT/2;
	qsort(values,COUNT,sizeof(*values),compare_int);
	for(int i=1;i<COUNT;i++)if(values[i-1]>values[i])sorted=false;
	check(sorted,"qsort sorts a thousand values");
	for(int i=0;i<COUNT;i++)keyed[i]=(struct keyed){(i*31)%7,i};
	qsort(keyed,COUNT,sizeof(*keyed),compare_key);
	for(int i=1;i<COUNT;i++)
		if(keyed[i-1].key>keyed[i].key||(keyed[i-1].key==keyed[i].key&&keyed[i-1].order>keyed[i].order))stable=false;
	check(stable,"qsort keeps equal keys in their order");
}

static void test_math(void){
	check(floor(-1.5)==-2.0&&floor(2.5)==2.0&&floorf(-0.5f)==-1.0f,"floor rounds down");
	check(ceil(-1.5)==-1.0&&ceil(1e10+0.5)==1e10+1.0&&ceilf(0.25f)==1.0f,"ceil rounds up beyond 32 bits");
	check(round(2.5)==3.0&&round(-2.5)==-3.0&&roundf(0.49f)==0.0f,"round takes halves away from zero");
	check(sqrt(2.0)==1.4142135623730951&&sqrtf(4.0f)==2.0f,"sqrt is exact in double precision");
}

static void test_crc32(void){
	static const char text[]="123456789";
	static uint8_t data[1027];
	uint32_t whole,parts;
	check(crc32(text,9)==0xcbf43926U,"crc32 of the check string");
	for(size_t i=0;i<sizeof(data);i++)data[i]=(uint8_t)(i*131+7);
	whole=crc32(data,sizeof(data));
	parts=crc32_update(crc32_update(crc32(data,3),data+3,500),data+503,sizeof(data)-503);
	check(whole==parts,"crc32 continues across unaligned pieces");
	check(crc32(data+1,0)==0,"crc32 of nothing");
}

static void test_auxv(void){
	check(getauxval(AT_PAGESZ)==4096,"getauxval reads the page size");
	check(getauxval(AT_ENTRY)!=0,"getauxval reads the entry point");
	#if defined(__aarch64__)
	check((getauxval(AT_HWCAP)&(HWCAP_FP|HWCAP_ASIMD))==(HWCAP_FP|HWCAP_ASIMD),"AT_HWCAP reports FP and Advanced SIMD");
	#endif
	check(getauxval(0x7fff)==0,"an unknown key reads as 0");
}

int main(void){
	test_bounded_copies();
	test_search();
	test_qsort();
	test_math();
	test_crc32();
	test_auxv();
	#if defined(__aarch64__)
	printf("libc string self test: hwcap %#lx hwcap2 %#lx\n",getauxval(AT_HWCAP),getauxval(AT_HWCAP2));
	#endif
	printf("libc string self test: %u failed\n",failures);
	return failures?1:0;
}
