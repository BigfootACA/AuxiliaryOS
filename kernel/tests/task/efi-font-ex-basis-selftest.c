/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-font-ex-basis-test"
#include"../../uefi/providers/hii/font-render-private.h"
#include"../../uefi/providers/hii/font-ex-private.h"
#include"../../uefi/providers/hii/font-variable-private.h"
#include<kernel/tests/selftest.h>

typedef efi_status(efiapi*generator_image_signature)(
	const efi_hii_font_glyph_generator_protocol*,const efi_hii_glyph_info*,uint8_t*,const efi_font_display_info*,
	efi_image_output*,int32_t*,int32_t*,bool
);
static_assert(__builtin_types_compatible_p(efi_hii_generate_glyph_image,generator_image_signature),"UEFI generator producer signature mismatch");

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void variable_bounds(void){
	efi_hii_glyph_info cell={3,5,-2,-1,4};
	static const unsigned packing[]={
		GIBT_VARIABILITY_BLOCK_1_BIT,GIBT_VARIABILITY_BLOCK_2_BIT,GIBT_VARIABILITY_BLOCK_4_BIT,
		GIBT_VARIABILITY_BLOCK_8_BIT,GIBT_VARIABILITY_BLOCK_16_BIT,GIBT_VARIABILITY_BLOCK_24_BIT,GIBT_VARIABILITY_BLOCK_32_BIT,
	};
	static const size_t sizes[]={2,4,8,15,30,45,60};
	bool valid=true;
	for(size_t i=0;i<ARRAY_SIZE(packing);i++){
		size_t size=SIZE_MAX;
		valid&=efi_hii_variable_payload_size(&cell,packing[i],&size)==EFI_SUCCESS&&size==sizes[i];
	}
	check(valid,"all seven UEFI variable encodings use bounded total pixel bits rather than invented row padding");
	size_t size=SIZE_MAX;
	check(
		efi_hii_variable_payload_size(&cell,3,&size)==EFI_INVALID_PARAMETER&&size==SIZE_MAX,
		"invalid packing leaves the caller's old length unchanged"
	);
	cell.width=cell.height=UINT16_MAX;
	check(
		efi_hii_variable_payload_size(&cell,GIBT_VARIABILITY_BLOCK_32_BIT,&size)==EFI_OUT_OF_RESOURCES&&size==SIZE_MAX,
		"oversized dimensions reject before multiplication or payload allocation"
	);
	cell=(efi_hii_glyph_info){1024,1024,0,0,0};
	check(
		efi_hii_variable_payload_size(&cell,GIBT_VARIABILITY_BLOCK_32_BIT,&size)==EFI_SUCCESS&&size==4*EFI_HII_GLYPH_PIXEL_LIMIT,
		"the maximum accepted pixel count has an exact bounded32-bit payload"
	);
	uint8_t bytes[sizeof(efi_hii_gibt_variability_block)+2];
	efi_hii_gibt_variability_block header={{EFI_HII_GIBT_GLYPH_VARIABILITY},{3,5,-2,-1,4},GIBT_VARIABILITY_BLOCK_1_BIT,{}};
	memcpy(bytes,&header,sizeof(header));
	bytes[sizeof(header)]=0xa6;
	bytes[sizeof(header)+1]=0x5b;
	efi_hii_variable_glyph glyph={0};
	check(
		efi_hii_variable_glyph_read(bytes,sizeof(bytes),&glyph)==EFI_SUCCESS&&glyph.size==2&&glyph.block_size==sizeof(bytes)&&
		glyph.cell.offset_x==-2&&glyph.cell.offset_y==-1&&glyph.bitmap==bytes+sizeof(header)&&glyph.bitmap[1]==0x5b,
		"variable view retains signed geometry and borrowed uninterpreted bitmap bytes"
	);
	efi_hii_variable_glyph saved=glyph;
	check(
		efi_hii_variable_glyph_read(bytes,sizeof(bytes)-1,&glyph)==EFI_INVALID_PARAMETER&&!memcmp(&glyph,&saved,sizeof(glyph)),
		"truncated variable payload preserves the complete previous view"
	);
	check(
		efi_hii_variable_glyph_read(bytes,sizeof(header)-1,&glyph)==EFI_INVALID_PARAMETER&&!memcmp(&glyph,&saved,sizeof(glyph)),
		"a partial variable header cannot expose geometry or bitmap pointers"
	);
	bytes[0]=EFI_HII_GIBT_GLYPH;
	check(efi_hii_variable_glyph_read(bytes,sizeof(bytes),&glyph)==EFI_INVALID_PARAMETER,"an ordinary glyph cannot claim the variable ABI");
	bytes[0]=EFI_HII_GIBT_GLYPH_VARIABILITY;
	bytes[offsetof(efi_hii_gibt_variability_block,glyph_pack_in_bits)]=255;
	check(efi_hii_variable_glyph_read(bytes,sizeof(bytes),&glyph)==EFI_INVALID_PARAMETER,"invalid generator packing is rejected before publication");
}

static void string_id_bounds(void){
	check(!efi_hii_font_ex_id_valid(NULL,0),"FontEx rejects a missing string package");
	efi_hii_string_package*package=calloc(1,sizeof(*package));
	if(check(package!=NULL,"allocate an empty FontEx string package")){
		package->entries=calloc(2,sizeof(*package->entries));
		package->capacity=package->count=2;
		package->fonts[0]=calloc(1,sizeof(*package->fonts[0]));
		if(check(package->entries&&package->fonts[0],"allocate valid low-string entries and font")){
			package->entries[0].text=(char16*)L"A";
			package->entries[0].units=1;
			package->entries[1].text=(char16*)L"B";
			package->entries[1].units=1;
			package->entries[1].font=1;
			efi_font_info*font=NULL;
			check(efi_hii_font_ex_string_id_resolve(package,UINT64_C(0x10001),&font)==EFI_SUCCESS&&font,
				"StringIdToImageEx high ID resolves its low 16-bit entry");
			check(efi_hii_font_ex_string_id_resolve(package,UINT64_C(0x10000),&font)==EFI_NOT_FOUND&&!font,
				"StringIdToImageEx high ID without a valid low entry fails safely");
			check(efi_hii_font_ex_string_id_resolve(package,UINT16_MAX,&font)==EFI_NOT_FOUND&&!font,
				"StringIdToImageEx accepts the complete 16-bit StringId boundary");
		}
	}
	if(package){
		free(package->fonts[0]);
		free(package->entries);
	}
	free(package);
}

static void font_name_bounds(void){
	const size_t units=2*EFI_HII_FONT_NAME_UNIT_LIMIT;
	struct{
		efi_hii_font_request request;
		uint8_t after[2*EFI_HII_FONT_NAME_UNIT_LIMIT*sizeof(char16)];
	}*target=malloc(sizeof(*target));
	efi_font_info*font=zalloc(sizeof(*font)+(units+1)*sizeof(char16));
	if(check(target&&font,"allocate a font with a long name")){
		bool kept=true;
		memset(target,0xa5,sizeof(*target));
		font->size=19;
		for(size_t i=0;i<units;i++)font->name[i]='F';
		efi_hii_font_request_set(&target->request,font);
		for(size_t i=0;i<sizeof(target->after);i++)kept&=target->after[i]==0xa5;
		check(kept&&target->request.size==19&&wcslen(target->request.name)==EFI_HII_FONT_NAME_UNIT_LIMIT-1,
			"a font name longer than a request holds is cut and leaves what follows alone");
	}
	free(font);
	free(target);
}

static void package_snapshot(void){
	static const efi_guid guid={0xa2719031,0xb2b6,0x4d23,{0x8e,0xdd,0x6f,0x76,0x4e,0x54,0x0b,0x39}};
	struct{efi_hii_font_style style;uint16_t size;char16 name[16];}info={EFI_HII_FONT_STYLE_BOLD,5,L"Generator"};
	uint8_t bytes[sizeof(efi_hii_gibt_variability_block)+2];
	efi_hii_gibt_variability_block block={{EFI_HII_GIBT_GLYPH_VARIABILITY},{3,5,-2,-1,4},GIBT_VARIABILITY_BLOCK_1_BIT,{}};
	memcpy(bytes,&block,sizeof(block));
	bytes[sizeof(block)]=0xa6;
	bytes[sizeof(block)+1]=0x5b;
	uint8_t*package=NULL;
	size_t size=0;
	if(!check(
		efi_hii_variable_font_package((void*)&info,0xfffd,&guid,bytes,sizeof(bytes),&package,&size)==EFI_SUCCESS,
		"build a complete generated font list with sparse high Unicode ID"
	))return;
	size_t checked=0;
	check(efi_hii_package_list_valid(package,size,&checked)&&checked==size,"generated list lengths, font header, skip and END pass real import validation");
	efi_hii_fonts fonts={0};
	if(check(efi_hii_fonts_parse(package,size,&fonts)==EFI_SUCCESS,"import a generated compact variable glyph through the ordinary package parser")){
		container_val(font,list_first(fonts.packages),efi_hii_font_package,node);
		const efi_hii_glyph*glyph=efi_hii_font_glyph_find(font,0xfffd);
		check(
			glyph&&glyph->encoding==EFI_HII_GLYPH_VARIABLE&&glyph->size==2&&glyph->bits==1&&glyph->bitmap[1]==0x5b&&
			font->cell.height==5&&font->style==EFI_HII_FONT_STYLE_BOLD&&!wcscmp(font->name,L"Generator"),
			"generated package retains font identity, variable payload and requested sparse code without extra glyphs"
		);
		check(!efi_hii_font_glyph_find(font,1)&&!efi_hii_font_glyph_find(font,0xfffc),"skip blocks never synthesize intervening glyph definitions");
	}
	efi_hii_fonts_free(&fonts);
	efi_hii_list record={.handle=41,.bytes=package,.size=size,.live=true};
	efi_hii_database state={.lists=&record.node,.bytes=size};
	efi_hii_font_catalog snapshot={0},borrowed={0};
	if(!check(efi_hii_font_catalog_snapshot(&state,&snapshot)==EFI_SUCCESS&&snapshot.copies&&snapshot.count==1,
		"snapshot complete raw font backing for a suspended generator call"))goto done;
	check(
		efi_hii_font_catalog_create(&state,&borrowed)==EFI_SUCCESS&&!borrowed.copies&&borrowed.count==1,
		"synchronous base Font keeps its existing borrowed catalog without duplicating all package bytes"
	);
	if(borrowed.choices){
		container_val(a,list_first(snapshot.choices),efi_hii_font_choice,node);
		container_val(b,list_first(borrowed.choices),efi_hii_font_choice,node);
		check(a->handle==b->handle&&a->offset==b->offset&&a->package->bytes!=b->package->bytes,
			"snapshot keeps source cursor identity while owning independent glyph backing");
	}
	efi_hii_font_catalog_free(&borrowed);
	free(package);
	package=NULL;
	record.bytes=NULL;
	record.size=0;
	record.live=false;
	efi_hii_font_request request={.size=5,.style=EFI_HII_FONT_STYLE_BOLD};
	memcpy(request.name,L"Generator",sizeof(L"Generator"));
	const efi_hii_font_choice*choice=efi_hii_font_select(&snapshot,&request);
	const efi_hii_glyph*glyph=efi_hii_font_catalog_glyph(&snapshot,choice,0xfffd);
	check(choice&&glyph&&glyph->bitmap[0]==0xa6&&glyph->bitmap[1]==0x5b,
		"nested package removal cannot invalidate a suspended catalog's bitmap or font selection");
	efi_hii_glyph_info geometry={0};
	check(
		efi_hii_font_glyph_metrics(&snapshot,&request,0xfffd,&geometry)==EFI_SUCCESS&&!memcmp(&geometry,&block.cell,sizeof(geometry)),
		"GetGlyphInfo basis reads real variable geometry without allocating EFI pixels or decoding its format"
	);
	request.size=10;
	request.mask=EFI_FONT_INFO_RESIZE;
	check(
		efi_hii_font_glyph_metrics(&snapshot,&request,0xfffd,&geometry)==EFI_SUCCESS&&geometry.width==6&&geometry.height==10&&
		geometry.offset_x==-4&&geometry.offset_y==-2&&geometry.advance_x==8,"geometry uses the same signed scaling as actual glyph rendering"
	);
	efi_hii_glyph_info saved=geometry;
	request.size=UINT16_MAX;
	check(
		efi_hii_font_glyph_metrics(&snapshot,&request,0xfffd,&geometry)==EFI_OUT_OF_RESOURCES&&!memcmp(&geometry,&saved,sizeof(geometry)),
		"oversized scaled geometry preserves the previous result and never creates a pixel allocation"
	);
	request.size=5;
	request.mask=0;
	efi_hii_render_glyph render={0};
	check(
		efi_hii_font_render_glyph(&snapshot,&request,0xfffd,false,&render)==EFI_UNSUPPORTED&&!render.coverage,
		"base Font continues rejecting opaque variable encoding until FontEx calls its actual generator"
	);
	check(efi_hii_font_glyph_metrics(&snapshot,&request,'A',&geometry)==EFI_NOT_FOUND,"geometry does not replace an absent requested character");
	request.name[0]='?';
	check(efi_hii_font_glyph_metrics(&snapshot,&request,'A',&geometry)==EFI_UNSUPPORTED,"unavailable family is distinct from a missing glyph");
done:
	efi_hii_font_catalog_free(&borrowed);
	efi_hii_font_catalog_free(&snapshot);
	check(!snapshot.choices&&!snapshot.copies&&!snapshot.count,"catalog teardown frees copied backing and all sparse metadata");
	free(package);
	package=NULL;
	size=123;
	check(
		efi_hii_variable_font_package((void*)&info,0,&guid,bytes,sizeof(bytes),&package,&size)==EFI_INVALID_PARAMETER&&!package&&size==123,
		"invalid generated code zero cannot publish output pointers or lengths"
	);
	check(
		efi_hii_variable_font_package((void*)&info,1,&guid,bytes,sizeof(bytes)-1,&package,&size)==EFI_INVALID_PARAMETER&&!package&&size==123,
		"truncated generated bytes leave the caller's original publication state unchanged"
	);
	if(check(efi_hii_variable_font_package((void*)&info,1,&guid,bytes,sizeof(bytes),&package,&size)==EFI_SUCCESS,
		"build glyph1 without a forbidden zero-count skip")){
		fonts=(efi_hii_fonts){0};
		check(efi_hii_fonts_parse(package,size,&fonts)==EFI_SUCCESS,"glyph1 generated package reimports successfully");
		efi_hii_fonts_free(&fonts);
	}
	free(package);
}

static void default_geometry(void){
	efi_hii_font_catalog catalog={0};
	efi_hii_font_request request={.size=EFI_GLYPH_HEIGHT};
	memcpy(request.name,L"sysdefault",sizeof(L"sysdefault"));
	efi_hii_glyph_info geometry={0};
	check(
		efi_hii_font_glyph_metrics(&catalog,&request,'A',&geometry)==EFI_SUCCESS&&geometry.width==8&&geometry.height==19&&geometry.advance_x==8,
		"system geometry uses the existing Latin glyph descriptor without allocating a bitmap"
	);
	check(efi_hii_font_glyph_metrics(&catalog,&request,0x4f60,&geometry)==EFI_NOT_FOUND,"unknown system glyph geometry remains unavailable");
	request.size=1;
	request.mask=EFI_FONT_INFO_RESIZE;
	check(
		efi_hii_font_glyph_metrics(&catalog,&request,'A',&geometry)==EFI_SUCCESS&&geometry.width==1&&geometry.height==1,
		"fractional resize rounds cell extents using the same rule as the rasterizer"
	);
}

static int font_ex_basis_selftest(void){
	passed=failed=0;
	variable_bounds();
	string_id_bounds();
	font_name_bounds();
	package_snapshot();
	default_geometry();
	log_info("EFI FontEx basis self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_font_ex_basis,"efi-font-ex-basis","FontEx variable glyph and callback snapshot basis",font_ex_basis_selftest,0);
