/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-unicode-collation-test"
#include"../../uefi/providers/unicode-collation/collation-private.h"
#include"../../uefi/providers/hii/font-render-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void hii_text_units(void){
	char16 pair[]={0xd83d,0xde00};
	char16 lone[]={0xd800};
	char16 reverse[]={0xde00,0xd83d};
	check(!efi_hii_character_valid(0xd800),"HII rejects a lone high surrogate code point");
	check(efi_hii_character_valid(0x1f600),"HII accepts a supplementary code point");
	check(!efi_hii_text_unit_valid(pair,0,2,false),"HII pair validation requires the low surrogate");
	check(efi_hii_text_unit_valid(pair,0,2,true),"HII accepts a valid surrogate pair");
	check(!efi_hii_text_unit_valid(lone,0,1,true),"HII rejects a truncated surrogate pair");
	check(!efi_hii_text_unit_valid(reverse,0,2,true),"HII rejects reversed surrogates");
}

static void hii_text_read(efi_domain*domain){
	efi_hii_database state={.domain=domain};
	uintn_t address=0;
	char16*text=NULL;
	size_t units=0;
	if(!check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&address),"allocate HII text probe"))return;
	char16*probe=(void*)mm_phys_to_virt(address);
	for(size_t i=0;i<31;i++)probe[i]=L'A';
	probe[31]=0xd83d;
	probe[32]=0xde00;
	probe[33]=0;
	check(efi_hii_font_text_read(&state,address,&text,&units)==EFI_SUCCESS&&units==33&&
		text[31]==0xd83d&&text[32]==0xde00,"HII text reader preserves a pair across its growth boundary");
	free(text);
	(void)efi_domain_free_owned(domain,address,1);
}

static void isolated(efi_domain*domain,efi_domain*foreign){
	efi_unicode_collation_state*state=efi_provider_state(domain,EFI_PROVIDER_UNICODE_COLLATION);
	uintn_t text=0,other=0,pattern=0,scratch=0,conversion=0;
	if(!check(state&&state->published,"publish UnicodeCollation protocols"))return;
	efi_unicode_collation_protocol*legacy=(void*)mm_phys_to_virt(state->backing);
	efi_unicode_collation_protocol*modern=(void*)mm_phys_to_virt(state->collation2);
	check(state->backing!=state->collation2&&
		!strcmp((void*)mm_phys_to_virt((uintn_t)legacy->supported_languages),"eng")&&
		!strcmp((void*)mm_phys_to_virt((uintn_t)modern->supported_languages),"en"),
		"publish distinct UnicodeCollation and UnicodeCollation2 language data");
	if(!check(
		!efi_domain_allocate_owned(domain,efi_bs_data,2,VM_READ|VM_WRITE,&text)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,2,VM_READ|VM_WRITE,&pattern)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,4,VM_READ|VM_WRITE,&scratch)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,2,VM_READ|VM_WRITE,&conversion)&&
		!efi_domain_allocate_owned(foreign,efi_bs_data,2,VM_READ|VM_WRITE,&other),"allocate independent argument pages"))return;
	char16*left=(void*)mm_phys_to_virt(text);
	char16*right=(void*)mm_phys_to_virt(pattern);
	char16*output=(void*)mm_phys_to_virt(conversion);
	char8*fat=(void*)mm_phys_to_virt(scratch);
	char16*case_units=(void*)mm_phys_to_virt(scratch);
	memcpy(left,L"A\u4f60\U0001f600",sizeof(L"A\u4f60\U0001f600"));
	memcpy(right,L"a\u4f60\U0001f600",sizeof(L"a\u4f60\U0001f600"));
	uint64_t args[3]={state->backing,text,pattern};
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STRICOLL,args)==0,"non-BMP and CJK case-folded comparison");
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==true,"supplementary wildcard matching");
	memcpy(right,L"*\U0001f600",sizeof(L"*\U0001f600"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==true,"wildcard suffix matching");
	memcpy(right,L"?A\U0001f600",sizeof(L"?A\U0001f600"));
	memcpy(left,L"AA\U0001f600",sizeof(L"AA\U0001f600"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==true,"question wildcard consumes one UTF16 code unit");
	memcpy(right,L"??\U0001f600",sizeof(L"??\U0001f600"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==true,"two question wildcards consume two UTF16 units");
	memcpy(left,L"b\U0001f600",sizeof(L"b\U0001f600"));
	memcpy(right,L"[a-c]\U0001f600",sizeof(L"[a-c]\U0001f600"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==true,"wildcard ranges match folded characters");
	right[1]='d';right[2]='-';right[3]='f';
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==false,"wildcard ranges reject characters outside the range");
	memcpy(right,L"[a-\U0001f600",sizeof(L"[a-\U0001f600"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==false,"malformed wildcard ranges are rejected");
	right[0]=0xd800;right[1]=0;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STRICOLL,args)==EFI_INVALID_PARAMETER,"lone high surrogate is rejected");
	right[0]=0xdc00;right[1]=0;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_META_IMATCH,args)==EFI_INVALID_PARAMETER,"lone low surrogate is rejected");
	uint64_t lower_args[2]={state->backing,scratch};
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_LOWER,lower_args)==EFI_SUCCESS,"case mapping writes through owned memory");
	memcpy(fat,L"a\u4f60\U0001f600",sizeof(L"a\u4f60\U0001f600"));
	uint64_t upper_args[2]={state->backing,scratch};
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_UPPER,upper_args)==EFI_SUCCESS,"upper case mapping preserves supplementary code points");
	check(case_units[0]=='A'&&case_units[1]==0x4f60&&case_units[2]==0xd83d&&case_units[3]==0xde00,"case mapping updates BMP units without splitting surrogate pairs");
	memcpy(fat,L"\U00010428",sizeof(L"\U00010428"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_UPPER,upper_args)==EFI_SUCCESS,"upper case maps supplementary letters");
	check(case_units[0]==0xd801&&case_units[1]==0xdc00,"upper case updates a supplementary surrogate pair");
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_LOWER,lower_args)==EFI_SUCCESS,"lower case maps supplementary letters");
	check(case_units[0]==0xd801&&case_units[1]==0xdc28,"lower case restores the supplementary pair");
	memset(fat,0,4);
	fat[0]='A';
	uint64_t fat_args[4]={state->backing,1,scratch,conversion};
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_FAT_TO_STR,fat_args)==EFI_SUCCESS,"FAT conversion emits a terminated UTF16 string");
	check(output[0]=='A'&&output[1]==0,"FAT conversion preserves the supplied byte and terminator");
	// leave bytes where the conversion buffer of this size comes from
	volatile uint8_t*used=malloc(201*sizeof(char16));
	if(used){
		for(size_t i=0;i<201*sizeof(char16);i++)used[i]=0xa5;
		free((void*)used);
	}
	fat_args[1]=200;
	bool clear=efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_FAT_TO_STR,fat_args)==EFI_SUCCESS;
	for(size_t i=1;i<=200;i++)clear=clear&&!output[i];
	check(clear,"FAT conversion returns nothing past the terminator");
	memcpy(left,L"A\u4f60\U0001f600",sizeof(L"A\u4f60\U0001f600"));
	uint64_t string_args[4]={state->backing,text,4,scratch};
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_TO_FAT,string_args)==1,"Unicode conversion reports substituted characters");
	check(fat[0]=='A'&&fat[1]=='_'&&fat[2]=='_'&&fat[3]=='_',"FAT conversion uppercases and substitutes unsupported characters");
	memcpy(left,L"a. b",sizeof(L"a. b"));
	string_args[2]=4;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_TO_FAT,string_args)==0,"FAT conversion skips separators and reports an 8.3 name");
	check(fat[0]=='A'&&fat[1]=='B',"FAT conversion copies only retained characters and does not terminate output");
	memcpy(left,L"\u00c9",sizeof(L"\u00c9"));
	string_args[2]=1;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_TO_FAT,string_args)==0&&
		(uint8_t)fat[0]==0xc9,"FAT conversion accepts uppercase Latin-1 letters");
	memcpy(left,L"\u00e9",sizeof(L"\u00e9"));
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STR_TO_FAT,string_args)==0&&
		(uint8_t)fat[0]==0xc9,"FAT conversion uppercases Latin-1 letters");
	args[1]=other;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STRICOLL,args)==EFI_INVALID_PARAMETER,"foreign Runtime pointers are rejected");
	args[1]=0;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STRICOLL,args)==EFI_INVALID_PARAMETER,"null comparison arguments are rejected");
	fat_args[1]=4;fat_args[2]=text;fat_args[3]=other;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_FAT_TO_STR,fat_args)==EFI_INVALID_PARAMETER,"foreign Runtime output pointers are rejected");
	fat_args[1]=0;fat_args[2]=text;fat_args[3]=conversion;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_FAT_TO_STR,fat_args)==EFI_INVALID_PARAMETER,"zero FAT sizes are rejected");
	if(!check(efi_domain_free_owned(domain,text,2)==EFI_SUCCESS&&
		efi_domain_free_owned(domain,pattern,2)==EFI_SUCCESS&&
		efi_domain_free_owned(domain,scratch,4)==EFI_SUCCESS&&
		efi_domain_free_owned(domain,conversion,2)==EFI_SUCCESS, "release test buffers")) return;
	(void)efi_domain_free_owned(foreign,other,2);
}

static void sorted(efi_domain*domain){
	efi_unicode_collation_state*state=efi_provider_state(domain,EFI_PROVIDER_UNICODE_COLLATION);
	if(!check(state!=NULL,"publish sorting state"))return;
	uintn_t left=0,right=0;
	if(!check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&left)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&right),"allocate sorting arguments"))return;
	memcpy((void*)mm_phys_to_virt(left),L"apple",sizeof(L"apple"));
	memcpy((void*)mm_phys_to_virt(right),L"banana",sizeof(L"banana"));
	uint64_t args[]={state->backing,left,right};
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STRICOLL,args)>0,"stable lexical ordering");
	args[2]=left;
	check(efi_provider_invoke(domain,EFI_PROVIDER_UNICODE_COLLATION,EFI_UNICODE_COLLATION_STRICOLL,args)==0,"equal strings sort together");
	(void)efi_domain_free_owned(domain,left,1);(void)efi_domain_free_owned(domain,right,1);
}

static int collation_selftest(void){
	efi_domain*a=efi_domain_create(13,EFI_EXECUTION_EL0),*b=efi_domain_create(13,EFI_EXECUTION_EL0);
	passed=failed=0;
	hii_text_units();
	if(a)hii_text_read(a);
	if(check(a&&b,"create isolated EFI Runtimes")&&
		check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"publish protocol tables"))isolated(a,b);
	if(a)sorted(a);
	if(a){(void)efi_domain_terminate(a);efi_domain_unref(a);}
	if(b){(void)efi_domain_terminate(b);efi_domain_unref(b);}
	log_info("EFI UnicodeCollation self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_unicode_collation,"efi-unicode-collation","Unicode collation and Runtime isolation",collation_selftest,SELFTEST_ALLOW_ENODEV);
