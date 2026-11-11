/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../pointer-test-model.h"
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_status(void){
	static pointer_test_trail trail;
	char text[POINTER_TEST_TEXT_MAX];
	pointer_test_trail_init(&trail);
	pointer_test_status(&trail,text,sizeof(text));
	check(!strcmp(text,"DEV:-,STAT:WAITING,X:-,Y:-"),
		"an empty trail says it is waiting");
	pointer_test_trail_source(&trail,true,2,3,0x1234,0x5678,0x0100);
	pointer_test_trail_add(&trail,12,34,true);
	pointer_test_status(&trail,text,sizeof(text));
	check(!strcmp(text,"DEV:2/0003:1234:5678:0100,STAT:PRESSED,X:12,Y:34"),
		"a pressed point reports its device and position");
	pointer_test_trail_source(&trail,true,2,3,0xabcd,0xef01,0x0100);
	pointer_test_trail_add(&trail,56,78,false);
	pointer_test_status(&trail,text,sizeof(text));
	check(!strcmp(text,"DEV:2/0003:abcd:ef01:0100,STAT:RELEASE,X:56,Y:78"),
		"a different source tuple and release state are reported");
	check(!pointer_test_trail_source(&trail,true,2,3,0xabcd,0xef01,0x0100),
		"identical hardware identity tuples cannot distinguish devices");
	pointer_test_trail_source(&trail,false,0,0,0,0,0);
	pointer_test_status(&trail,text,sizeof(text));
	check(!strcmp(text,"DEV:-,STAT:RELEASE,X:56,Y:78"),
		"an event without source information does not reuse a previous identity");
	check(!strcmp(pointer_test_identity_note(),
		"Devices with identical bus, vendor, product and version cannot be distinguished."),
		"the identity limitation is clearly described");
}

static void test_ring(void){
	static pointer_test_trail trail;
	const pointer_test_point*point;
	pointer_test_trail_init(&trail);
	for(unsigned index=0;index<5;index++)
		pointer_test_trail_add(&trail,(int32_t)index,(int32_t)index+10,index&1);
	check(trail.count==5&&pointer_test_trail_at(&trail,0)->x==0&&
		pointer_test_trail_at(&trail,4)->y==14,
		"points keep their insertion order");
	for(unsigned index=5;index<POINTER_TEST_POINTS+3U;index++)
		pointer_test_trail_add(&trail,(int32_t)index,0,false);
	check(trail.count==POINTER_TEST_POINTS,
		"the trail keeps at most its capacity");
	point=pointer_test_trail_at(&trail,0);
	check(point&&point->x==3,"the oldest points are dropped from the ring");
	check(!pointer_test_trail_at(&trail,POINTER_TEST_POINTS),
		"reading past the points is refused");
}

static void test_reset(void){
	static pointer_test_trail trail;
	char text[POINTER_TEST_TEXT_MAX];
	pointer_test_trail_init(&trail);
	pointer_test_trail_add(&trail,1,2,true);
	pointer_test_trail_reset(&trail);
	check(trail.count==0&&!trail.known&&!trail.down,
		"reset empties the trail and its state");
	pointer_test_status(&trail,text,sizeof(text));
	check(!strcmp(text,"DEV:-,STAT:WAITING,X:-,Y:-"),
		"reset returns the waiting status");
}

int main(void){
	test_status();
	test_ring();
	test_reset();
	if(failures){
		printf("pointer-test selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("pointer-test selftest: all checks passed");
	return 0;
}
