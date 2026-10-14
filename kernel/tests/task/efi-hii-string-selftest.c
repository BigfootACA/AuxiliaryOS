/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-string-test"
#include"../../uefi/providers/hii/string-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;
static const char16 windows[]={0,0x80,0x100,0x300,0x2000,0x2080,0x2100,0x3000,0x80,0xc0,0x400,0x600,0x900,0x3040,0x30a0,0xff00};

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void decoded(const uint8_t*bytes,size_t size,const char16*expected,const char*description){
	char16*text=NULL;
	size_t units=0,used=0;
	efi_status status=efi_hii_scsu_decode(bytes,size,windows,&text,&units,&used,NULL);
	check(status==EFI_SUCCESS&&used==size&&units==wcslen(expected)+1&&!memcmp(text,expected,units*sizeof(*text)),description);
	free(text);
}

static void codecs(void){
	static const uint8_t static_quote[]={0x05,0x21,0};
	static const uint8_t dynamic[]={0x12,0xa1,0xb3,0};
	static const uint8_t defined[]={0x18,0xfb,0x81,0};
	static const uint8_t quoted[]={0x0e,0x4f,0x60,0};
	static const uint8_t unicode[]={0x0f,0x4f,0x60,0x59,0x7d,0,0};
	static const uint8_t unicode_quote[]={0x0f,0xf0,0xe0,0x01,0xe0,0};
	static const uint8_t extended[]={0x0b,0x01,0xec,0x80,0};
	static const uint8_t unicode_extended[]={0x0f,0xf1,0x01,0xec,0x80,0};
	static const uint8_t unicode_define[]={0x0f,0xe8,0xfb,0x81,0};
	static const uint8_t gap_define[]={0x18,0x68,0x80,0};
	static const uint8_t controls[]={0x7f,0,7,0x7f,1,16,0x7f,0x20,0x7f,0x2b,0};
	static const uint8_t literal_del[]={0x01,0x7f,0};
	decoded(static_quote,sizeof(static_quote),L"\u2021","SCSU quote selects the package static window");
	decoded(dynamic,sizeof(dynamic),L"\u0421\u0433","SCSU selected dynamic window decodes Cyrillic");
	decoded(defined,sizeof(defined),L"\u0371","SCSU fixed-offset definition decodes Greek");
	decoded(quoted,sizeof(quoted),L"\u4f60","SCSU quoted Unicode preserves Chinese code units");
	decoded(unicode,sizeof(unicode),L"\u4f60\u597d","SCSU Unicode mode consumes pairs including its null terminator");
	decoded(unicode_quote,sizeof(unicode_quote),L"\ue001","Unicode quoting escapes a command-valued high byte");
	decoded(extended,sizeof(extended),L"\U0001f600","SCSU extended window emits the actual UTF16 surrogate pair");
	decoded(unicode_extended,sizeof(unicode_extended),L"\U0001f600","Unicode-mode extended definition returns to single-byte mode");
	decoded(unicode_define,sizeof(unicode_define),L"\u0371","Unicode-mode window definition uses the same fixed offsets");
	decoded(gap_define,sizeof(gap_define),L"\ue000","dynamic window indices skip the CJK range as required by SCSU");
	decoded(controls,sizeof(controls),L"\uf707\uf810\uf620\uf62b","UEFI SCSU controls become canonical UCS2 font and style hints");
	decoded(literal_del,sizeof(literal_del),L"\x7f","quoted DEL remains a literal character instead of starting a font control");
	static const uint8_t invalid[][4]={{0x0c,0,0,0},{0x18,0xa8,0,0},{0x0f,0xf2,0,0}};
	for(size_t i=0;i<ARRAY_SIZE(invalid);i++){
		char16*text=NULL;
		size_t units=0,used=0;
		check(
			efi_hii_scsu_decode(invalid[i],sizeof(invalid[i]),windows,&text,&units,&used,NULL)==EFI_INVALID_PARAMETER&&!text,
			"reserved SCSU commands and reserved offsets reject the whole string"
		);
	}
	for(size_t size=0;size<sizeof(quoted);size++){
		char16*text=NULL;
		size_t units=0,used=0;
		check(
			efi_hii_scsu_decode(quoted,size,windows,&text,&units,&used,NULL)==EFI_INVALID_PARAMETER&&!text,
			"truncated commands and missing terminators do not publish partial decoded text"
		);
	}
	uint8_t unaligned[]={0xff,'A',0,0x60,0x4f,0,0};
	char16*text=NULL;
	size_t units=0,used=0;
	check(
		efi_hii_ucs2_decode(unaligned+1,sizeof(unaligned)-1,&text,&units,&used)==EFI_SUCCESS&&units==3&&used==6&&!wcscmp(text,L"A\u4f60"),
		"UCS2 copies complete little-endian code units from unaligned package bytes"
	);
	free(text);
	static const uint8_t rejected_controls[][4]={{0x7f,0x10,0,0},{0x7f,1,0,0},{0x0e,0xf0,0,0},{0x0e,0xfc,0xff,0}};
	for(size_t i=0;i<ARRAY_SIZE(rejected_controls);i++){
		text=NULL;
		size_t length=i==1?2:sizeof(rejected_controls[i]);
		check(
			efi_hii_scsu_decode(rejected_controls[i],length,windows,&text,&units,&used,NULL)==EFI_INVALID_PARAMETER&&!text,
			"unknown/truncated controls and reserved private characters reject the complete decoded string"
		);
	}
	static const uint8_t reserved_ucs2[]={0,0xf0,0,0};
	text=NULL;
	check(
		efi_hii_ucs2_decode(reserved_ucs2,sizeof(reserved_ucs2),&text,&units,&used)==EFI_INVALID_PARAMETER&&!text,
		"UCS2 package input cannot smuggle reserved private-use glyph values"
	);
	check(efi_hii_language_valid("en-US;en-GB",true)&&!efi_hii_language_valid("en-US;",true)&&
		!efi_hii_language_valid("zh--Hans",false)&&!efi_hii_language_valid("en-US;en-GB",false),
		"language arrays and scalar tags reject empty subtags and invalid delimiters");
}

static void release(void*data){
	efi_domain_unref(data);
}

static void native(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a private HII String Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"atomically publish complete String and Database protocols"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	size_t regions=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))regions++;
	char*argv[]={"/efi/hii-string-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-hii-string",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual native five-method String fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native String fixture");
		user_task_discard(child);
	}else check(
		!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native strings, aliases, ID reservations, fonts, mutation, export/reimport and synchronous notification ABI pass"
	);
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	size_t remaining=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))remaining++;
	check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&
		regions==remaining&&!domain->provider_calls,
		"all text buffers, font output pools, notify argument mappings and guest stacks return to baseline"
	);
	efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
	check(state&&!state->bytes,"removed String packages retain no private raw content");
	check(!efi_domain_destroy(domain),"destroy Runtime with no retained String method activity");
	(void)efi_domain_query(domain,&after);
	check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,"String teardown reclaims the complete physical Runtime");
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int string_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/hii-string-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	codecs();
	native();
	log_info("EFI HII string self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hii_string,"efi-hii-string","Native HII String and bounded Unicode package codecs",string_selftest,SELFTEST_ALLOW_ENODEV);
