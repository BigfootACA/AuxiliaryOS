/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-render-private.h"

static efi_status system_glyph(const efi_hii_font_catalog*catalog,uint16_t character,efi_hii_render_glyph*out){
	const efi_hii_glyph*glyph=efi_hii_font_catalog_glyph(catalog,NULL,character);
	if(glyph){
		size_t size=0;
		efi_status status=efi_hii_glyph_coverage(glyph,&out->coverage,&size);
		if(status!=EFI_SUCCESS)return status;
		out->cell=glyph->cell;
		out->nonspacing=!!(glyph->attributes&EFI_GLYPH_NON_SPACING);
		return EFI_SUCCESS;
	}
	if((character<32||character>126)&&character!=0xfffd)return EFI_NOT_FOUND;
	const font_desc*descriptor=font_desc_lookup_by_id("thin-ascii");
	if(!descriptor)return EFI_NOT_FOUND;
	font source={.font=descriptor};
	void*bitmap=NULL;
	if(font_direct_get_bitmap(&source,character==0xfffd?0:character,&bitmap))return EFI_NOT_FOUND;
	uint8_t*coverage=zalloc(EFI_GLYPH_WIDTH*EFI_GLYPH_HEIGHT);
	if(!coverage)return EFI_OUT_OF_RESOURCES;
	for(unsigned y=0;y<descriptor->height&&y<EFI_GLYPH_HEIGHT;y++)for(unsigned x=0;x<EFI_GLYPH_WIDTH;x++)
		coverage[y*EFI_GLYPH_WIDTH+x]=(((const uint8_t*)bitmap)[y]&(1U<<(7-x)))?255:0;
	out->coverage=coverage;
	out->cell=(efi_hii_glyph_info){EFI_GLYPH_WIDTH,EFI_GLYPH_HEIGHT,0,0,EFI_GLYPH_WIDTH};
	return EFI_SUCCESS;
}

static bool system_matches(const efi_hii_font_request*request){
	return (!wcscmp(request->name,L"sysdefault")||(request->mask&EFI_FONT_INFO_ANY_FONT))&&
		(request->size==EFI_GLYPH_HEIGHT||(request->mask&(EFI_FONT_INFO_ANY_SIZE|EFI_FONT_INFO_RESIZE)))&&
		(!request->style||(request->mask&(EFI_FONT_INFO_ANY_STYLE|EFI_FONT_INFO_RESTYLE)));
}

static efi_status scale_cell(efi_hii_glyph_info*glyph,unsigned target,unsigned original){
	if(!target||!original||target==original)return EFI_SUCCESS;
	efi_hii_glyph_info cell=*glyph;
	size_t width=((size_t)cell.width*target+original-1)/original,height=((size_t)cell.height*target+original-1)/original;
	if(width>UINT16_MAX||height>UINT16_MAX||width*height>EFI_HII_GLYPH_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	int64_t x=(int64_t)cell.offset_x*target/original,y=(int64_t)cell.offset_y*target/original,a=(int64_t)cell.advance_x*target/original;
	if(x<INT16_MIN||x>INT16_MAX||y<INT16_MIN||y>INT16_MAX||a<INT16_MIN||a>INT16_MAX)return EFI_OUT_OF_RESOURCES;
	*glyph=(efi_hii_glyph_info){width,height,x,y,a};
	return EFI_SUCCESS;
}

efi_status efi_hii_font_glyph_metrics(
	const efi_hii_font_catalog*catalog,const efi_hii_font_request*request,uint16_t character,efi_hii_glyph_info*out
){
	if(!catalog||!request||!out)return EFI_INVALID_PARAMETER;
	const efi_hii_font_choice*choice=efi_hii_font_select(catalog,request);
	if(!choice&&!system_matches(request))return EFI_UNSUPPORTED;
	const efi_hii_glyph*glyph=efi_hii_font_catalog_glyph(catalog,choice,character);
	efi_hii_glyph_info cell;
	if(glyph)cell=glyph->cell;
	else{
		if(choice||((character<32||character>126)&&character!=0xfffd))return EFI_NOT_FOUND;
		const font_desc*descriptor=font_desc_lookup_by_id("thin-ascii");
		if(!descriptor)return EFI_NOT_FOUND;
		font source={.font=descriptor};
		void*bitmap=NULL;
		if(font_direct_get_bitmap(&source,character==0xfffd?0:character,&bitmap))return EFI_NOT_FOUND;
		cell=(efi_hii_glyph_info){EFI_GLYPH_WIDTH,EFI_GLYPH_HEIGHT,0,0,EFI_GLYPH_WIDTH};
	}
	efi_status status=EFI_SUCCESS;
	if(request->mask&EFI_FONT_INFO_RESIZE)status=scale_cell(&cell,request->size,choice?choice->package->cell.height:EFI_GLYPH_HEIGHT);
	if(status==EFI_SUCCESS)*out=cell;
	return status;
}

static efi_status scale(efi_hii_render_glyph*glyph,unsigned target,unsigned original){
	if(!target||!original||target==original)return EFI_SUCCESS;
	efi_hii_glyph_info cell=glyph->cell,scaled=cell;
	efi_status status=scale_cell(&scaled,target,original);
	if(status!=EFI_SUCCESS)return status;
	size_t width=scaled.width,height=scaled.height;
	uint8_t*pixels=NULL;
	if(width&&height)pixels=malloc(width*height);
	if(width&&height&&!pixels)return EFI_OUT_OF_RESOURCES;
	for(size_t row=0;row<height;row++)for(size_t column=0;column<width;column++)
		pixels[row*width+column]=glyph->coverage[MIN(cell.height-1,row*original/target)*cell.width+MIN(cell.width-1,column*original/target)];
	free(glyph->coverage);
	glyph->coverage=pixels;
	glyph->cell=scaled;
	return EFI_SUCCESS;
}

static efi_status restyle(efi_hii_render_glyph*glyph,uint32_t styles){
	if(!styles||!glyph->coverage)return EFI_SUCCESS;
	size_t width=glyph->cell.width,height=glyph->cell.height;
	uint8_t*copy=malloc(width*height);
	if(!copy)return EFI_OUT_OF_RESOURCES;
	memcpy(copy,glyph->coverage,width*height);
	for(size_t y=0;y<height;y++)for(size_t x=0;x<width;x++){
		size_t offset=(styles&EFI_HII_FONT_STYLE_ITALIC)?(height-1-y)/4:0;
		bool on=x>=offset&&copy[y*width+x-offset];
		if((styles&EFI_HII_FONT_STYLE_BOLD)&&x>offset)on|=copy[y*width+x-offset-1]!=0;
		if((styles&(EFI_HII_FONT_STYLE_SHADOW|EFI_HII_FONT_STYLE_EMBOSS))&&x&&y)on|=copy[(y-1)*width+x-1]!=0;
		if(styles&EFI_HII_FONT_STYLE_OUTLINE){
			bool neighbor=(x&&copy[y*width+x-1])||(x+1<width&&copy[y*width+x+1])||(y&&copy[(y-1)*width+x])||
				(y+1<height&&copy[(y+1)*width+x]);
			on=neighbor&&!copy[y*width+x];
		}
		if((styles&EFI_HII_FONT_STYLE_UNDERLINE)&&y==height-1)on=true;
		if((styles&EFI_HII_FONT_STYLE_DBL_UNDER)&&(y==height-1||(height>2&&y==height-3)))on=true;
		glyph->coverage[y*width+x]=on?255:0;
	}
	free(copy);
	return EFI_SUCCESS;
}

efi_status efi_hii_font_render_glyph(
	const efi_hii_font_catalog*catalog,const efi_hii_font_request*request,uint16_t character,bool replace,efi_hii_render_glyph*out
){
	memzero(out,sizeof(*out));
	const efi_hii_font_choice*choice=efi_hii_font_select(catalog,request);
	efi_status status=EFI_NOT_FOUND;
	unsigned native_size=EFI_GLYPH_HEIGHT;
	uint32_t native_style=0;
	if(choice){
		const efi_hii_glyph*glyph=efi_hii_font_catalog_glyph(catalog,choice,character);
		if(!glyph&&replace){
			glyph=efi_hii_font_catalog_glyph(catalog,choice,0xfffd);
			out->unknown=true;
		}
		if(glyph){
			size_t size=0;
			status=efi_hii_glyph_coverage(glyph,&out->coverage,&size);
			out->cell=glyph->cell;
			out->nonspacing=!!(glyph->attributes&EFI_GLYPH_NON_SPACING);
		}
		native_size=choice->package->cell.height;
		native_style=choice->package->style;
	}else if(system_matches(request))status=system_glyph(catalog,character,out);
	if(status==EFI_NOT_FOUND&&replace){
		status=system_glyph(catalog,0xfffd,out);
		out->unknown=true;
		native_size=EFI_GLYPH_HEIGHT;
		native_style=0;
	}
	if(status!=EFI_SUCCESS)return status;
	if((request->mask&EFI_FONT_INFO_RESIZE)&&request->size)status=scale(out,request->size,native_size);
	if(status==EFI_SUCCESS&&(request->mask&EFI_FONT_INFO_RESTYLE))status=restyle(out,request->style&~native_style);
	if(status!=EFI_SUCCESS){
		free(out->coverage);
		out->coverage=NULL;
	}else for(unsigned y=0;y<out->cell.height;y++)for(unsigned x=0;x<out->cell.width;x++){
		if(!out->coverage[y*out->cell.width+x])continue;
		out->ink_right=MAX(out->ink_right,x+1);
		out->ink_bottom=MAX(out->ink_bottom,y+1);
	}
	return status;
}
