/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-font-render-test"
#include"../../uefi/providers/hii/font-render-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release(void*data){
	efi_domain_unref(data);
}

static void isolation(void){
	efi_domain*a=efi_domain_create(8,EFI_EXECUTION_EL0),*b=efi_domain_create(8,EFI_EXECUTION_EL0);
	if(!check(a&&b,"create independent Font method address spaces"))goto done;
	if(!check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"publish actual Font protocols in both Runtimes"))goto done;
	uintn_t memory=0,foreign=0;
	if(!check(
		!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&memory)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign),"allocate local and foreign output pages"
	))goto done;
	efi_hii_database*state=efi_provider_state(a,EFI_PROVIDER_HII_DATABASE);
	efi_hii_font_request request;
	check(efi_hii_font_request_read(state,foreign,&request)==EFI_INVALID_PARAMETER,"Font display info cannot come from a foreign Runtime");
	uint64_t args[]={state->font_interface,'A',0,foreign,0};
	check(efi_hii_font_get_glyph(state,args)==EFI_INVALID_PARAMETER,"GetGlyph cannot publish a pixel pointer into foreign memory");
	char16 text[]={'A',0};
	memcpy((void*)mm_phys_to_virt(memory),text,sizeof(text));
	char16*copy=NULL;
	size_t units=0;
	check(efi_hii_font_text_read(state,memory,&copy,&units)==EFI_SUCCESS&&units==1&&copy[0]=='A',"Font text snapshot copies actual readable UTF16");
	free(copy);
	copy=NULL;
	check(efi_hii_font_text_read(state,foreign,&copy,&units)==EFI_INVALID_PARAMETER&&!copy,"Font text snapshot rejects foreign physical addresses");
	efi_hii_font_catalog catalog={0};
	check(efi_hii_font_catalog_create(state,&catalog)==EFI_SUCCESS,"create a font catalog without any imported glyph packages");
	memzero(&request,sizeof(request));
	request.size=19;
	memcpy(request.name,L"sysdefault",sizeof(L"sysdefault"));
	efi_hii_render_glyph glyph={0};
	check(
		efi_hii_font_render_glyph(&catalog,&request,'A',false,&glyph)==EFI_SUCCESS&&glyph.cell.width==8&&glyph.cell.height==19,
		"system font reuses the existing kernel glyph bitmap in a nineteen-row EFI cell"
	);
	free(glyph.coverage);
	check(
		efi_hii_font_render_glyph(&catalog,&request,0x4f60,false,&glyph)==EFI_NOT_FOUND,
		"absent default Unicode glyph is not falsely reported as supported"
	);
	check(
		efi_hii_font_render_glyph(&catalog,&request,0x4f60,true,&glyph)==EFI_SUCCESS&&glyph.unknown&&glyph.coverage,
		"unknown-glyph replacement returns explicit warning metadata with actual replacement pixels"
	);
	free(glyph.coverage);
	efi_hii_font_catalog_free(&catalog);
done:
	if(a){
		(void)efi_domain_terminate(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_terminate(b);
		efi_domain_unref(b);
	}
}

static void native(bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native Font rendering Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"atomically publish all four real Font methods"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	size_t regions=0;
	for(list*l=list_first(domain->regions);l;l=list_next(l))regions++;
	char*argv[]={fault?"/efi/font-render-fault.efi":"/efi/font-render-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-font-render",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load native Font enumeration/glyph/text/GOP fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native Font rendering fixture");
		user_task_discard(child);
	}else{
		int error=task_join(child,&code);
		if(fault)check(!error&&code!=0,"Font GOP callback fault kills only its Runtime");
		else check(
			!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"all four native methods, signed metrics, masks, clipping, wrapping, row/column ABI and black-transparent GOP pixels pass"
		);
	}
	task_put(pin);
	if(fault){
		uint64_t deadline=timer_read_milliseconds()+3000;
		do{
			(void)efi_domain_query(domain,&after);
			if(after.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(timer_read_milliseconds()<deadline);
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault cleanup returns staged row Pools, text pixels, coverage, guest stacks and domain mappings"
		);
	}else{
		(void)efi_domain_query(domain,&after);
		size_t remaining=0;
		for(list*l=list_first(domain->regions);l;l=list_next(l))remaining++;
		check(
			after.state==EFI_DOMAIN_LIVE&&after.free_pages==before.free_pages&&regions==remaining&&!domain->provider_calls,
			"successful Font operations return all row/glyph/output Pools and temporary screen mappings"
		);
		efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
		check(
			state&&!state->bytes&&state->font_cursors&&state->font_cursor_count==2,
			"only returned enumeration cursors survive; queries without FontHandle allocate no hidden cursor state"
		);
		check(!efi_domain_destroy(domain),"destroy Font Runtime after completed rendering callbacks");
		(void)efi_domain_query(domain,&after);
		check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,"Font teardown reclaims every Runtime allocation");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int font_render_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/font-render-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	isolation();
	native(false);
	native(true);
	log_info("EFI Font rendering self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_font_render,"efi-font-render","Native HII Font selection and rendering",font_render_selftest,SELFTEST_ALLOW_ENODEV);
