/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-font-packages-test"
#include"../../uefi/providers/hii/font-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct font_fixture{
	uint8_t bytes[2048];
	size_t at;
}font_fixture;

static void append(font_fixture*fixture,const void*bytes,size_t size){
	memcpy(fixture->bytes+fixture->at,bytes,size);
	fixture->at+=size;
}

static size_t begin(font_fixture*fixture,efi_hii_glyph_info cell){
	size_t start=fixture->at;
	efi_hii_font_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_FONTS},
		.hdr_size=sizeof(header)+sizeof(L"Fixture"),
		.glyph_block_offset=sizeof(header)+sizeof(L"Fixture"),
		.cell=cell,
	};
	append(fixture,&header,sizeof(header));
	append(fixture,L"Fixture",sizeof(L"Fixture"));
	return start;
}

static void finish_font(font_fixture*fixture,size_t start){
	uint8_t end=EFI_HII_GIBT_END;
	append(fixture,&end,sizeof(end));
	uint32_t header=(uint32_t)EFI_HII_PACKAGE_FONTS<<EFI_HII_PACKAGE_TYPE_SHIFT|(uint32_t)(fixture->at-start);
	memcpy(fixture->bytes+start,&header,sizeof(header));
}

static void start_list(font_fixture*fixture){
	memzero(fixture,sizeof(*fixture));
	efi_hii_package_list_header list={.guid={0xd8a897b3,0xb26c,0x449a,{0x81,0x85,0x50,0x1c,0x4b,0x87,0x15,0x29}}};
	append(fixture,&list,sizeof(list));
}

static void end_list(font_fixture*fixture){
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	append(fixture,&end,sizeof(end));
	efi_hii_package_list_header list;
	memcpy(&list,fixture->bytes,sizeof(list));
	list.length=fixture->at;
	memcpy(fixture->bytes,&list,sizeof(list));
}

static efi_hii_font_package*first_font(efi_hii_fonts*fonts){
	list*node=list_first(fonts->packages);
	return node?container_of(node,efi_hii_font_package,node):NULL;
}

static void stream_test(void){
	font_fixture fixture;
	start_list(&fixture);
	size_t start=begin(&fixture,(efi_hii_glyph_info){9,2,-2,3,10});
	static const uint8_t skip[]={EFI_HII_GIBT_SKIP1,64};
	append(&fixture,skip,sizeof(skip));
	static const uint8_t glyph[]={EFI_HII_GIBT_GLYPH_DEFAULT,0x80,0x80,0x40,0};
	append(&fixture,glyph,sizeof(glyph));
	static const uint8_t duplicate[]={EFI_HII_GIBT_DUPLICATE,'A',0};
	append(&fixture,duplicate,sizeof(duplicate));
	efi_hii_gibt_defaults_block defaults={{EFI_HII_GIBT_DEFAULTS},{3,1,1,-2,-1}};
	append(&fixture,&defaults,sizeof(defaults));
	static const uint8_t multiple[]={EFI_HII_GIBT_GLYPHS_DEFAULT,2,0,0xa0,0x40};
	append(&fixture,multiple,sizeof(multiple));
	static const uint8_t extension[]={EFI_HII_GIBT_EXT1,0x7e,4,0xaa};
	append(&fixture,extension,sizeof(extension));
	finish_font(&fixture,start);
	end_list(&fixture);
	efi_hii_fonts fonts={0};
	if(check(efi_hii_fonts_parse(fixture.bytes,fixture.at,&fonts)==EFI_SUCCESS,"parse default, duplicate, defaults-change, multi and extension glyph stream")){
		efi_hii_font_package*font=first_font(&fonts);
		check(font&&font->count==4&&fonts.metadata<4096,"sparse skipped characters allocate only actual glyph descriptors");
		const efi_hii_glyph*a=efi_hii_font_glyph_find(font,'A'),*b=efi_hii_font_glyph_find(font,'B'),*c=efi_hii_font_glyph_find(font,'C');
		check(a&&b&&a->bitmap==b->bitmap&&!memcmp(&a->cell,&b->cell,sizeof(a->cell)),"backward glyph duplicate copies exact bitmap and cell metadata");
		check(
			c&&c->cell.offset_x==1&&c->cell.offset_y==-2&&c->cell.advance_x==-1&&c->cell.width==3,
			"signed offsets and negative advance survive defaults changes"
		);
		check(!efi_hii_font_glyph_find(font,1)&&!efi_hii_font_glyph_find(font,'E'),"sparse holes and undefined glyphs remain absent");
		uint8_t*pixels=NULL;
		size_t size=0;
		if(check(a&&efi_hii_glyph_coverage(a,&pixels,&size)==EFI_SUCCESS&&size==18,"decode odd-width glyph rows to independent coverage")){
			check(pixels[0]==255&&pixels[8]==255&&pixels[10]==255&&!pixels[9]&&!pixels[1],"glyph bitmap row padding and MSB pixel order are preserved");
		}
		free(pixels);
		struct{efi_hii_font_style style;uint16_t size;char16 name[8];}info={0,2,L"Fixture"};
		check(efi_hii_fonts_have(&fonts,(const void*)&info),"registered font metadata matches family, style and cell height");
		info.size=3;
		check(!efi_hii_fonts_have(&fonts,(const void*)&info),"font sizes cannot match merely by family name");
	}
	efi_hii_fonts_free(&fonts);
}

static void simple_test(void){
	font_fixture fixture;
	start_list(&fixture);
	efi_hii_simple_font_package_hdr header={
		.header={.length=sizeof(header)+2*sizeof(efi_narrow_glyph)+sizeof(efi_wide_glyph),.type=EFI_HII_PACKAGE_SIMPLE_FONTS},
		.narrow_glyphs_cnt=2,
		.wide_glyphs_cnt=1,
	};
	append(&fixture,&header,sizeof(header));
	efi_narrow_glyph narrow={.weight='B',.attrs=EFI_GLYPH_NON_SPACING};
	narrow.glyph_col1[0]=0x80;
	append(&fixture,&narrow,sizeof(narrow));
	narrow.weight='A';
	narrow.attrs=0;
	append(&fixture,&narrow,sizeof(narrow));
	efi_wide_glyph wide={.weight=0x4f60,.attrs=EFI_GLYPH_WIDE};
	wide.glyph_col1[0]=0x80;
	wide.glyph_col2[1]=0x40;
	append(&fixture,&wide,sizeof(wide));
	end_list(&fixture);
	efi_hii_fonts fonts={0};
	if(check(efi_hii_fonts_parse(fixture.bytes,fixture.at,&fonts)==EFI_SUCCESS,"import unordered narrow and wide simple-font arrays")){
		efi_hii_font_package*font=first_font(&fonts);
		const efi_hii_glyph*b=efi_hii_font_glyph_find(font,'B'),*w=efi_hii_font_glyph_find(font,0x4f60);
		check(font->simple&&b&&b->cell.advance_x==0,"nonspacing simple glyph retains zero advance");
		check(w&&w->cell.width==16&&w->cell.height==19&&w->size==38,"wide glyph uses both independent19-row column arrays");
		uint8_t*pixels=NULL;
		size_t size=0;
		if(check(w&&efi_hii_glyph_coverage(w,&pixels,&size)==EFI_SUCCESS&&size==16*19,"normalize simple wide glyph coverage"))
			check(pixels[0]==255&&pixels[25]==255&&!pixels[8]&&!pixels[24],"second column is addressed by its own row and high bit");
		free(pixels);
	}
	efi_hii_fonts_free(&fonts);
}

static bool rejected(font_fixture*fixture){
	efi_hii_fonts fonts={0};
	efi_status status=efi_hii_fonts_parse(fixture->bytes,fixture->at,&fonts);
	efi_hii_fonts_free(&fonts);
	return status==EFI_INVALID_PARAMETER;
}

static void malformed_test(void){
	font_fixture fixture;
	start_list(&fixture);
	size_t start=begin(&fixture,(efi_hii_glyph_info){8,1,0,0,8});
	static const uint8_t glyph[]={EFI_HII_GIBT_GLYPH_DEFAULT,0xaa,EFI_HII_GIBT_DUPLICATE,1,0};
	append(&fixture,glyph,sizeof(glyph));
	finish_font(&fixture,start);
	end_list(&fixture);
	efi_hii_font_package_hdr header;
	memcpy(&header,fixture.bytes+start,sizeof(header));
	size_t stream=start+header.glyph_block_offset;
	fixture.bytes[stream+3]=2;
	check(rejected(&fixture),"font duplicate cannot refer to its own code point");
	fixture.bytes[stream+3]=3;
	check(rejected(&fixture),"font duplicate cannot refer to future glyphs");
	fixture.bytes[stream+3]=0;
	check(rejected(&fixture),"glyph stream code zero cannot serve as an alias source");
	fixture.bytes[stream+3]=1;
	fixture.bytes[stream]=EFI_HII_GIBT_GLYPHS_DEFAULT;
	fixture.bytes[stream+1]=0xff;
	fixture.bytes[stream+2]=0xff;
	check(rejected(&fixture),"multi-glyph count must fit its complete bitmap bytes");
	fixture.bytes[stream]=EFI_HII_GIBT_EXT1;
	fixture.bytes[stream+2]=0;
	check(rejected(&fixture),"font extended block cannot have zero length");
	fixture.bytes[stream]=EFI_HII_GIBT_EXT4;
	memset(fixture.bytes+stream+2,0xff,4);
	check(rejected(&fixture),"font extended length cannot escape its package");
	header.glyph_block_offset=sizeof(header)-1;
	memcpy(fixture.bytes+start,&header,sizeof(header));
	check(rejected(&fixture),"GlyphBlockOffset cannot point inside the fixed font header");
	header.glyph_block_offset=header.hdr_size;
	header.hdr_size=UINT32_MAX;
	memcpy(fixture.bytes+start,&header,sizeof(header));
	check(rejected(&fixture),"font header length cannot point outside raw backing");
	header.hdr_size=sizeof(header)+sizeof(L"Fixture");
	memcpy(fixture.bytes+start,&header,sizeof(header));
	memset(fixture.bytes+start+sizeof(header),'x',sizeof(L"Fixture"));
	check(rejected(&fixture),"font family needs a complete bounded UTF16 terminator");
}

static void limits_test(void){
	font_fixture fixture;
	start_list(&fixture);
	for(unsigned i=0;i<6;i++){
		size_t start=begin(&fixture,(efi_hii_glyph_info){0});
		static const uint8_t many[]={EFI_HII_GIBT_GLYPHS_DEFAULT,0xff,0xff};
		append(&fixture,many,sizeof(many));
		finish_font(&fixture,start);
	}
	end_list(&fixture);
	efi_hii_fonts fonts={0};
	check(
		efi_hii_fonts_parse(fixture.bytes,fixture.at,&fonts)==EFI_OUT_OF_RESOURCES&&fonts.metadata<=EFI_HII_FONT_METADATA_LIMIT,
		"font metadata expansion is capped before allocating indexes from tiny multi-glyph packages"
	);
	efi_hii_fonts_free(&fonts);
	start_list(&fixture);
	size_t start=begin(&fixture,(efi_hii_glyph_info){UINT16_MAX,UINT16_MAX,0,0,1});
	finish_font(&fixture,start);
	end_list(&fixture);
	check(efi_hii_fonts_parse(fixture.bytes,fixture.at,&fonts)==EFI_OUT_OF_RESOURCES,"oversized font cells cannot trigger pixel allocation or bitmap overflow");
	efi_hii_fonts_free(&fonts);
	start_list(&fixture);
	start=begin(&fixture,(efi_hii_glyph_info){1,1,0,0,1});
	efi_hii_gibt_variability_block variable={{EFI_HII_GIBT_GLYPH_VARIABILITY},{1,1,-1,2,1},4,{}};
	append(&fixture,&variable,sizeof(variable));
	uint8_t bitmap=0x80;
	append(&fixture,&bitmap,sizeof(bitmap));
	finish_font(&fixture,start);
	end_list(&fixture);
	if(check(efi_hii_fonts_parse(fixture.bytes,fixture.at,&fonts)==EFI_SUCCESS,"variable-format glyphs preserve bounded payload and explicit packing")){
		const efi_hii_glyph*glyph=efi_hii_font_glyph_find(first_font(&fonts),1);
		check(glyph&&glyph->encoding==EFI_HII_GLYPH_VARIABLE&&glyph->bits==4&&glyph->size==1,"variable glyph index retains generator-required encoding metadata");
		uint8_t*pixels=NULL;
		size_t size=0;
		check(efi_hii_glyph_coverage(glyph,&pixels,&size)==EFI_UNSUPPORTED&&!pixels,"unknown variable format is not falsely rendered as ordinary monochrome");
	}
	efi_hii_fonts_free(&fonts);
}

static void release(void*data){
	efi_domain_unref(data);
}

static void native(void){
	file*f=NULL;
	if(!check(!file_open(NULL,&f,"/efi/font-package-probe.efi",FILE_ROX),"native font package fixture is available"))return;
	file_unref(f);
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create isolated native font import Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish real package and string services"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	char*argv[]={"/efi/font-package-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-font-package",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load native font package validation and registration fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native font package fixture");
		user_task_discard(child);
	}else check(
		!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native New/Update/export/reimport and parsed string-font registration pass"
	);
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&!domain->provider_calls,
		"success and failed font imports return every temporary guest Pool and image allocation"
	);
	check(!efi_domain_destroy(domain),"destroy font import Runtime after completed calls");
	(void)efi_domain_query(domain,&after);
	check(
		after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,
		"font import Runtime teardown reclaims all domain mappings"
	);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int font_packages_selftest(void){
	passed=failed=0;
	stream_test();
	simple_test();
	malformed_test();
	limits_test();
	native();
	log_info("EFI HII font package self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hii_font_packages,"efi-hii-font-packages","HII font package indexes and glyph coverage",font_packages_selftest,0);
