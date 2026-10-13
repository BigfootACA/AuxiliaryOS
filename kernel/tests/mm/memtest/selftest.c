/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "memtest-private.h"

/*
 * memtest=<size>, with an optional K, M or G suffix. A bare memtest or an
 * unparseable value means the default, which is small enough that leaving
 * memtest on a production command line costs a fraction of a second.
 */
static size_t memtest_parse_size(void){
	const char*p=selftest_get_argument("memtest");
	size_t val=0,mul=1;
	if(!p)return MEMTEST_DEF_SIZE;
	while(*p>='0'&&*p<='9'){
		size_t d=(size_t)(*p-'0');
		// refuse to wrap, a silently tiny region would look like a pass
		if(val>(SIZE_MAX-d)/10)return MEMTEST_DEF_SIZE;
		val=val*10+d;
		p++;
	}
	if(val==0)return MEMTEST_DEF_SIZE;
	switch(*p){
		case 'g':case 'G':mul=SIZE_1GB;break;
		case 'm':case 'M':mul=SIZE_1MB;break;
		case 'k':case 'K':mul=SIZE_1KB;break;
		case 0:mul=1;break;
		default:return MEMTEST_DEF_SIZE;
	}
	// and refuse to wrap on the suffix either
	if(val>SIZE_MAX/mul)return MEMTEST_DEF_SIZE;
	return val*mul;
}

static int memtest_main(void){
	memtest_report report;
	char size[64],avail[64];
	size_t len=memtest_parse_size(),free_bytes;
	memzero(&report,sizeof(report));
	free_bytes=mm_page_free_count()*PAGE_SIZE;
	/*
	 * Leave the allocator something to work with. The tester needs the log
	 * to keep running, and the log allocates.
	 */
	if(len>free_bytes/2)len=free_bytes/2;
	if(len<PAGE_SIZE)len=PAGE_SIZE;
	log_info(
		"=== kernel memory test start: %s of %s free ===",
		readable_float(size,len),
		readable_float(avail,free_bytes)
	);
	memtest_pages(len,&report);
	memtest_vmalloc(len<SIZE_1MB?len:SIZE_1MB,&report);
	memtest_slab(&report);
	if(report.have_bad)log_error(
		"first bad word at 0x%"FMT_HN": expected 0x%"FMT_HN", got 0x%"FMT_HN,
		report.bad_addr,report.bad_expect,report.bad_actual
	);
	log_info(
		"=== kernel memory test done: %"FMT_S" passed, %"FMT_S" failed, %"FMT_S" bad words ===",
		report.tests_run-report.tests_failed,
		report.tests_failed,report.errors
	);
	return report.tests_failed||report.errors?EIO:0;
}

REGISTER_SELFTEST(memtest,"memtest","memtest","kernel memory test",memtest_main,SELFTEST_DEFAULT);
