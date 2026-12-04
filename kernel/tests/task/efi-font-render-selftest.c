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

static void layout_boundaries(void){
	static const uint16_t codes[]={
		' ','-','A','D',0x00a0,0x058a,0x0f0b,0x1361,0x1680,0x17d5,0x2000,0x2001,0x2002,0x2003,0x2004,0x2005,
		0x2006,0x2008,0x2009,0x200a,0x2010,0x2011,0x2012,0x2013,0x2014,0x202f,0x205f,
	};
	static const uint8_t bitmap[]={0xa0,0x40,0xa0};
	efi_hii_glyph glyphs[ARRAY_SIZE(codes)];
	memzero(glyphs,sizeof(glyphs));
	for(size_t i=0;i<ARRAY_SIZE(codes);i++)glyphs[i]=(efi_hii_glyph){
		.code=codes[i],.cell={3,3,0,1,4},.bitmap=bitmap,.size=sizeof(bitmap),.stride=1,.bits=1,
	};
	efi_hii_font_package font={.name=L"Fixture",.cell={3,3,0,1,4},.glyphs=glyphs,.count=ARRAY_SIZE(glyphs)};
	efi_hii_font_choice choice={.package=&font};
	efi_hii_font_catalog catalog={.choices=&choice.node,.count=1};
	efi_hii_font_request request={.size=3};
	memcpy(request.name,L"Fixture",sizeof(L"Fixture"));
	uint32_t flags=EFI_HII_OUT_FLAG_WRAP;
	bool all=true;
	for(size_t i=0;i<ARRAY_SIZE(codes);i++){
		if(codes[i]=='A'||codes[i]=='D'||codes[i]==0x2014)continue;
		char16 text[]={'A',codes[i],'A'};
		efi_hii_text_layout layout={0};
		efi_status status=efi_hii_text_prepare(&catalog,&request,text,ARRAY_SIZE(text),NULL,flags,8,&layout);
		bool nonbreak=codes[i]==0x00a0||codes[i]==0x2011||codes[i]==0x202f;
		all&=status==EFI_SUCCESS&&layout.row_count==(nonbreak?1:2)&&layout.items[2].row==(nonbreak?0:1);
		efi_hii_text_layout_free(&layout);
	}
	check(all,"all UEFI Unicode spaces/hyphens offer breaks while NBSP, NNBSP and nonbreaking hyphen do not");
	char16 paired[]={'A',0x2014,0x2014,'A'},before[]={'A',0x2014};
	efi_hii_text_layout layout={0};
	check(
		efi_hii_text_prepare(&catalog,&request,paired,ARRAY_SIZE(paired),NULL,flags,8,&layout)==EFI_SUCCESS&&
		layout.row_count==3&&layout.items[1].row==1&&layout.items[2].row==1&&layout.items[3].row==2,
		"wrap before and after an em-dash pair without ever splitting the pair"
	);
	efi_hii_text_layout_free(&layout);
	check(
		efi_hii_text_prepare(&catalog,&request,before,ARRAY_SIZE(before),NULL,flags,4,&layout)==EFI_SUCCESS&&
		layout.row_count==2&&layout.items[1].row==1,"em dash supplies a break before its own overflowing cell"
	);
	efi_hii_text_layout_free(&layout);
	char16 explicit[]={'A','\r','\n','A','\f','A',0x2028,'A',0x2029,'A'};
	check(
		efi_hii_text_prepare(&catalog,&request,explicit,ARRAY_SIZE(explicit),NULL,0,100,&layout)==EFI_SUCCESS&&layout.row_count==5,
		"CRLF counts once and form feed, line separator and paragraph separator force rows"
	);
	efi_hii_text_layout_free(&layout);
	check(
		efi_hii_text_prepare(&catalog,&request,explicit,ARRAY_SIZE(explicit),NULL,EFI_HII_IGNORE_LINE_BREAK,100,&layout)==EFI_SUCCESS&&
		layout.row_count==1,"IGNORE_LINE_BREAK suppresses every mandatory Unicode break"
	);
	efi_hii_text_layout_free(&layout);
	char16 zero_width[]={'A',0x200b,'A'};
	check(
		efi_hii_text_prepare(&catalog,&request,zero_width,ARRAY_SIZE(zero_width),NULL,flags,4,&layout)==EFI_SUCCESS&&
		layout.row_count==2&&!layout.items[1].visible&&layout.items[2].row==1,
		"zero-width space wraps without producing a replacement glyph or cursor advance"
	);
	efi_hii_text_layout_free(&layout);
	struct{efi_hii_font_style style;uint16_t size;char16 name[8];}information={0,3,L"Fixture"};
	efi_hii_string_package*package=zalloc(sizeof(*package));
	if(!check(package!=NULL,"allocate control font mappings without a large kernel stack frame"))return;
	package->fonts[1]=(void*)&information;
	request.mask=EFI_FONT_INFO_ANY_FONT|EFI_FONT_INFO_ANY_SIZE|EFI_FONT_INFO_ANY_STYLE;
	char16 controls[]={0xf701,0xf806,0xf620,'A',0xf621,'A'};
	check(
		efi_hii_text_prepare(&catalog,&request,controls,ARRAY_SIZE(controls),package,0,100,&layout)==EFI_SUCCESS&&
		layout.items[3].glyph.cell.width==3&&layout.items[3].glyph.coverage[1]&&layout.items[5].glyph.coverage[1]==0,
		"family, half-point size and bold controls override ANY masks and restore plain glyph coverage"
	);
	efi_hii_text_layout_free(&layout);
	free(package);
	request.mask=0;
	glyphs[3].cell=(efi_hii_glyph_info){3,3,-1,1,-2};
	char16 signed_text[]={'D','A'};
	check(
		efi_hii_text_prepare(&catalog,&request,signed_text,ARRAY_SIZE(signed_text),NULL,0,100,&layout)==EFI_SUCCESS&&
		layout.items[0].x==0&&layout.items[1].x==-2&&layout.width==2,
		"negative cell offsets and advances retain signed pen positions without unsigned expansion"
	);
	efi_hii_text_layout_free(&layout);
	request.name[0]='?';
	efi_hii_render_glyph glyph={0};
	check(efi_hii_font_render_glyph(&catalog,&request,'A',false,&glyph)==EFI_NOT_FOUND,"an unavailable font family cannot silently draw system A");
	free(glyph.coverage);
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
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault cleanup returns staged row Pools, text pixels, coverage, guest stacks and domain mappings"
		);
	}else{
		(void)efi_domain_query(domain,&after);
		size_t remaining=0;
		for(list*l=list_first(domain->regions);l;l=list_next(l))remaining++;
		check(
			after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&
			regions==remaining&&!domain->provider_calls,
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
	layout_boundaries();
	isolation();
	native(false);
	native(true);
	log_info("EFI Font rendering self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_font_render,"efi-font-render","Native HII Font selection and rendering",
	font_render_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
