/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "scrollback-selftest"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../video/console/scrollback.h"

static unsigned passed;
static unsigned failed;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static void put(vconsole_scrollback*sb,const char*text){
	for(size_t i=0;i<strlen(text);i++)vconsole_scrollback_putc(sb,text[i]);
}

static bool row_is(vconsole_scrollback*sb,size_t row,const char*expected){
	char data[64];
	size_t lengths[1];
	size_t length=strlen(expected);
	if(length>sizeof(data))return false;
	memzero(data,sizeof(data));
	if(vconsole_scrollback_snapshot(sb,row,1,data,sizeof(data),lengths)!=1)
		return false;
	if(lengths[0]!=length||memcmp(data,expected,length)!=0){
		log_error("row %zu: got %zu bytes \"%.*s\", expected \"%s\"",
			row,lengths[0],(int)lengths[0],data,expected);
		return false;
	}
	return true;
}

static bool rows_are(vconsole_scrollback*sb,const char*const*rows,size_t count){
	if(vconsole_scrollback_rows(sb)!=count)return false;
	for(size_t i=0;i<count;i++)if(!row_is(sb,i,rows[i]))return false;
	return true;
}

static bool accounting_ok(vconsole_scrollback*sb){
	size_t total=0;
	for(size_t i=0;i<sb->row_count;i++){
		vconsole_scrollback_row*row=&sb->rows[(sb->row_head+i)%sb->row_capacity];
		total+=row->length;
	}
	return total==sb->used&&sb->used<=sb->capacity&&sb->row_count<=sb->row_capacity;
}

static void test_wrap(void){
	static const char*const first[]={"abcd","e"};
	static const char*const full[]={"abcd",""};
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,4,128,32)==0,"initialize exact-width ring");
	put(&sb,"abcd");
	check(rows_are(&sb,first,1),"an exact-width line stays in one row");
	put(&sb,"e");
	check(rows_are(&sb,first,2),"the next byte starts a wrapped row");
	check(accounting_ok(&sb),"row lengths account for every stored byte");
	vconsole_scrollback_free(&sb);

	check(vconsole_scrollback_init(&sb,4,128,32)==0,"initialize full newline ring");
	put(&sb,"abcd\n");
	check(rows_are(&sb,full,2),"a newline after an exact-width row starts an empty row");
	vconsole_scrollback_free(&sb);
}

static void test_controls(void){
	static const char*const rows[]={"a       b","c"};
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,16,128,32)==0,"initialize control ring");
	put(&sb,"a\tb\r\nc");
	check(rows_are(&sb,rows,2),"tab, carriage return and newline update row layout");
	vconsole_scrollback_free(&sb);
}

static void test_row_eviction(void){
	static const char*const rows[]={"bb","cc","dd"};
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,2,128,3)==0,"initialize row-limited ring");
	put(&sb,"aabbccdd");
	check(rows_are(&sb,rows,3),"row descriptors evict the oldest complete line");
	check(accounting_ok(&sb),"row eviction releases its bytes");
	vconsole_scrollback_free(&sb);
}

static void test_byte_eviction(void){
	static const char*const rows[]={"cdef"};
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,8,4,8)==0,"initialize byte-limited ring");
	put(&sb,"abcdef");
	check(rows_are(&sb,rows,1),"one oversized row keeps only its newest bytes");
	check(accounting_ok(&sb),"byte eviction keeps the ring accounting exact");
	vconsole_scrollback_free(&sb);
}

static void test_partial_wrap(void){
	static const char*const rows[]={"abcd"};
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,16,8,8)==0,"initialize wrapping ring");
	put(&sb,"1234567\nabcd");
	check(sb.head==7,"the retained row starts at the end of the byte ring");
	check(rows_are(&sb,rows,1),"a row crossing the byte-ring end is readable");
	vconsole_scrollback_free(&sb);
}

static void test_snapshots(void){
	static const char*const back2[]={"r0","r1"};
	static const char*const back1[]={"r0","r1","r2"};
	static const char*const live[]={"r0","r1","r2",""};
	char data[4][8];
	size_t lengths[4],actual=0;
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,4,128,32)==0,"initialize snapshot ring");
	put(&sb,"r0\nr1\nr2\n");
	check(vconsole_scrollback_back_limit(&sb,2)==2,"back limit reserves the viewport");
	check(vconsole_scrollback_snapshot_tail(
		&sb,2,2,&data[0][0],8,lengths,&actual
	)==2&&actual==2,"snapshot two rows behind the live tail");
	check(memcmp(data[0],back2[0],2)==0&&memcmp(data[1],back2[1],2)==0,
		"back snapshot starts at the requested row");
	check(vconsole_scrollback_snapshot_tail(
		&sb,1,3,&data[0][0],8,lengths,&actual
	)==3&&actual==1,"partial back snapshot clamps to available history");
	check(memcmp(data[0],back1[0],2)==0&&memcmp(data[1],back1[1],2)==0&&
		memcmp(data[2],back1[2],2)==0,"partial back snapshot keeps row order");
	check(vconsole_scrollback_snapshot_tail(
		&sb,0,4,&data[0][0],8,lengths,&actual
	)==4&&actual==0,"live snapshot returns the viewport at the tail");
	check(lengths[0]==2&&lengths[1]==2&&lengths[2]==2&&lengths[3]==0,
		"live snapshot reports each row length");
	check(rows_are(&sb,live,4),"snapshot leaves the ring unchanged");
	vconsole_scrollback_free(&sb);
}

static void test_resize(void){
	char data[5];
	size_t lengths[1];
	vconsole_scrollback sb;
	check(vconsole_scrollback_init(&sb,8,128,32)==0,"initialize resize ring");
	put(&sb,"abcdefgh");
	vconsole_scrollback_resize(&sb,5);
	memzero(data,sizeof(data));
	check(vconsole_scrollback_snapshot(&sb,0,1,data,sizeof(data),lengths)==1,
		"snapshot a row after narrowing the console");
	check(lengths[0]==5&&memcmp(data,"abcde",5)==0,
		"narrowing clips old rows to the new stride");
	vconsole_scrollback_free(&sb);
}

static int scrollback_selftest(void){
	passed=0,failed=0;
	test_wrap();
	test_controls();
	test_row_eviction();
	test_byte_eviction();
	test_partial_wrap();
	test_snapshots();
	test_resize();
	log_info("scrollback self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(scrollback,"scrollback",
	"bounded console history indexing and snapshots",
	scrollback_selftest,SELFTEST_DEFAULT);
