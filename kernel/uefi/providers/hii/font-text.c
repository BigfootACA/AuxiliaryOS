/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-text-private.h"
#include<kernel/firmware/efi-variable.h>

efi_status efi_hii_font_text_complete(efi_domain*domain,void*data,efi_status status){
	efi_hii_font_text_result*result=data;
	if(status==EFI_SUCCESS){
		if(result->pool&&mm_copy_to_user(domain->mm,result->pool,result->rows,result->count*sizeof(*result->rows)))status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS&&result->column_address&&mm_copy_to_user(domain->mm,result->column_address,result->columns,result->units*sizeof(*result->columns)))
			status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS&&result->count_address&&mm_copy_to_user(domain->mm,result->count_address,&result->count,sizeof(uintn_t)))
			status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS&&result->row_address&&mm_copy_to_user(domain->mm,result->row_address,&result->pool,sizeof(uintn_t)))
			status=EFI_INVALID_PARAMETER;
	}
	if(status!=EFI_SUCCESS&&result->pool)(void)efi_domain_free_pool(domain,result->pool);
	free(result->rows);
	free(result->columns);
	free(result);
	return status;
}

efi_status efi_hii_font_string_resolve(
	efi_hii_database*state,const uint64_t*args,efi_hii_strings*strings,efi_hii_string_package**package,char16**text,size_t*units
){
	uint16_t id=args[3];
	if(!args[2]||!id)return EFI_INVALID_PARAMETER;
	efi_hii_list*record=efi_hii_list_find(state,args[2]);
	if(!record)return EFI_NOT_FOUND;
	char language[256];
	if(args[4]){
		size_t i=0;
		for(;i<sizeof(language);i++){
			if(mm_copy_from_user(state->domain->mm,language+i,args[4]+i,1))return EFI_INVALID_PARAMETER;
			if(!language[i])break;
		}
		if(i==sizeof(language))return EFI_INVALID_PARAMETER;
	}else{
		static const efi_guid global={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};
		uintn_t size=sizeof(language);
		efi_status status=efi_variable_get(state->domain,L"PlatformLang",&global,NULL,&size,language);
		if(status==EFI_NOT_FOUND)memcpy(language,"en-US",sizeof("en-US"));
		else if(status==EFI_BUFFER_TOO_SMALL)return EFI_INVALID_LANGUAGE;
		else if(status!=EFI_SUCCESS)return status;
		else if(!size||language[size-1]||memchr(language,0,size-1))return EFI_INVALID_LANGUAGE;
	}
	if(!efi_hii_language_valid(language,false))return args[4]?EFI_INVALID_PARAMETER:EFI_INVALID_LANGUAGE;
	efi_status status=efi_hii_strings_parse(record->bytes,record->size,strings);
	if(status!=EFI_SUCCESS)return status;
	*package=efi_hii_string_language(strings,language,true);
	efi_hii_string_entry*entry=*package?efi_hii_string_resolve(*package,id):NULL;
	if(!entry){
		for(list*l=list_first(strings->packages);l;l=list_next(l)){
			container_val(other,l,efi_hii_string_package,node);
			if(efi_hii_string_resolve(other,id))return EFI_INVALID_LANGUAGE;
		}
		return EFI_NOT_FOUND;
	}
	if(entry->units>EFI_HII_TEXT_UNIT_LIMIT)return EFI_OUT_OF_RESOURCES;
	*text=malloc(entry->units*sizeof(char16));
	if(!*text)return EFI_OUT_OF_RESOURCES;
	memcpy(*text,entry->text,entry->units*sizeof(char16));
	*units=entry->units-1;
	return EFI_SUCCESS;
}

static bool right_on(const efi_hii_text_item*item,size_t width){
	const efi_hii_glyph_info*cell=&item->glyph.cell;
	return item->glyph.ink_right&&item->x+cell->offset_x+item->glyph.ink_right>(int64_t)width;
}

static bool bottom_on(const efi_hii_text_layout*layout,const efi_hii_text_row*row,uint32_t flags,size_t width,size_t height,size_t margin){
	for(size_t i=row->start;i<row->end;i++){
		const efi_hii_text_item*item=layout->items+i;
		if(!item->visible||!item->glyph.ink_bottom)continue;
		if((flags&(EFI_HII_OUT_FLAG_CLIP_CLEAN_X|EFI_HII_OUT_FLAG_WRAP))&&right_on(item,width-margin))continue;
		const efi_hii_glyph_info*cell=&item->glyph.cell;
		int64_t left=item->x+cell->offset_x+(int64_t)margin,top=(int64_t)row->y+row->ascent-cell->height-cell->offset_y;
		if(left>=(int64_t)width||left+cell->width<=0)continue;
		if(top+item->glyph.ink_bottom>(int64_t)height)return true;
	}
	return false;
}

void efi_hii_font_paint_item(
	const efi_hii_text_layout*layout,const efi_hii_text_item*item,uint32_t flags,size_t margin,efi_image_input*image,uint8_t*coverage,bool background_only
){
	const efi_hii_text_row*row=layout->rows+item->row;
	const efi_hii_glyph_info*cell=&item->glyph.cell;
	size_t width=image->width,height=image->height,row_height=row->ascent+row->descent;
	int64_t pen=item->x+(int64_t)margin,left=pen+cell->offset_x,top=(int64_t)row->y+row->ascent-cell->height-cell->offset_y;
	bool transparent=(flags&EFI_HII_OUT_FLAG_TRANSPARENT)||item->glyph.nonspacing;
	if(!transparent){
		int64_t right=MAX(pen+cell->advance_x,left+cell->width);
		for(size_t py=row->y;py<MIN(height,row->y+row_height);py++)
			for(int64_t px=MAX(0,MIN(pen,left));px<MIN((int64_t)width,right);px++){
				image->bitmap[py*width+px]=item->background;
				coverage[py*width+px]=1;
			}
	}
	if(background_only)return;
	for(size_t y=0;y<cell->height;y++)for(size_t x=0;x<cell->width;x++){
		int64_t px=left+x,py=top+y;
		if(px<0||py<0||px>=(int64_t)width||py>=(int64_t)height)continue;
		bool on=item->glyph.coverage[y*cell->width+x]!=0;
		if(!on&&transparent)continue;
		image->bitmap[(size_t)py*width+px]=on?item->foreground:item->background;
		coverage[(size_t)py*width+px]=1;
	}
}

efi_status efi_hii_font_text_paint(
	efi_hii_text_layout*layout,const efi_hii_font_request*request,uint32_t flags,size_t width,size_t height,
	size_t margin,efi_image_input*image,uint8_t**coverage,efi_hii_font_text_result*result
){
	if(width*height>EFI_HII_IMAGE_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	image->width=width;
	image->height=height;
	image->bitmap=calloc(width*height,sizeof(*image->bitmap));
	*coverage=calloc(width*height,1);
	result->rows=calloc(layout->row_count,sizeof(*result->rows));
	result->columns=malloc(MAX(layout->units,1)*sizeof(*result->columns));
	if(!image->bitmap||!*coverage||!result->rows||!result->columns)return EFI_OUT_OF_RESOURCES;
	result->units=layout->units;
	for(size_t i=0;i<layout->units;i++)result->columns[i]=UINTN_MAX;
	for(size_t i=0;i<width*height;i++)image->bitmap[i]=request->background;
	for(size_t row_index=0;row_index<layout->row_count;row_index++){
		efi_hii_text_row*row=layout->rows+row_index;
		size_t row_height=row->ascent+row->descent;
		if(row->y>=height)break;
		if((flags&EFI_HII_OUT_FLAG_CLIP_CLEAN_Y)&&bottom_on(layout,row,flags,width,height,margin))break;
		efi_hii_row_info info={.line_height=row_height,.line_width=MAX(row->width,0),.baseline_offset=row->descent};
		if(flags&EFI_HII_OUT_FLAG_CLIP_CLEAN_Y){
			info.line_height=MIN(row_height,height-row->y);
			info.baseline_offset=MAX(row->descent-(int64_t)(row_height-info.line_height),0);
		}
		if(flags&(EFI_HII_OUT_FLAG_CLIP_CLEAN_X|EFI_HII_OUT_FLAG_WRAP))info.line_width=0;
		bool shown=false;
		for(size_t i=row->start;i<row->end;i++){
			efi_hii_text_item*item=layout->items+i;
			if(!item->visible)continue;
			efi_hii_glyph_info*cell=&item->glyph.cell;
			if((flags&(EFI_HII_OUT_FLAG_CLIP_CLEAN_X|EFI_HII_OUT_FLAG_WRAP))&&right_on(item,width-margin))continue;
			int64_t pen=item->x+(int64_t)margin,left=pen+cell->offset_x,top=(int64_t)row->y+row->ascent-cell->height-cell->offset_y;
			if(left>=(int64_t)width||left+cell->width<=0||top>=(int64_t)height||top+cell->height<=0)continue;
			if(!shown)info.start_index=i;
			info.end_index=i;
			shown=true;
			result->columns[i]=MAX(left,0);
			if(flags&(EFI_HII_OUT_FLAG_CLIP_CLEAN_X|EFI_HII_OUT_FLAG_WRAP))
				info.line_width=MAX(info.line_width,MIN(width,(size_t)MAX(pen+cell->advance_x,left+cell->width)));
			efi_hii_font_paint_item(layout,item,flags,margin,image,*coverage,false);
		}
		if(shown)result->rows[result->count++]=info;
	}
	return EFI_SUCCESS;
}

efi_status efi_hii_font_string(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	bool id=method==EFI_HII_FONT_STRING_ID;
	uint32_t flags=args[1];
	uintn_t info=id?args[5]:args[3],output=id?args[6]:args[4],x=id?args[7]:args[5],y=id?args[8]:args[6];
	uintn_t row_address=id?args[9]:args[7],count_address=id?args[10]:args[8],column_address=id?args[11]:args[9];
	if(flags&~UINT32_C(0xff)||((flags&(EFI_HII_OUT_FLAG_CLIP_CLEAN_X|EFI_HII_OUT_FLAG_CLIP_CLEAN_Y))&&!(flags&EFI_HII_OUT_FLAG_CLIP))||
		((flags&EFI_HII_OUT_FLAG_WRAP)&&(flags&EFI_HII_OUT_FLAG_CLIP_CLEAN_X)))return EFI_INVALID_PARAMETER;
	if(!efi_hii_output(state,output,sizeof(uintn_t))||(row_address&&!count_address))return EFI_INVALID_PARAMETER;
	if((row_address&&!efi_hii_output(state,row_address,sizeof(uintn_t)))||(count_address&&!efi_hii_output(state,count_address,sizeof(uintn_t))))
		return EFI_INVALID_PARAMETER;
	uintn_t target=0;
	if(mm_copy_from_user(state->domain->mm,&target,output,sizeof(target)))return EFI_INVALID_PARAMETER;
	if(!target&&(flags&(EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_WRAP|EFI_HII_OUT_FLAG_TRANSPARENT|EFI_HII_DIRECT_TO_SCREEN)))return EFI_INVALID_PARAMETER;
	size_t width=UINT16_MAX,height=UINT16_MAX;
	if(target){
		efi_image_output destination;
		if(mm_copy_from_user(state->domain->mm,&destination,target,sizeof(destination))||x>=destination.width||y>=destination.height)
			return EFI_INVALID_PARAMETER;
		width=destination.width-x;
		height=destination.height-y;
	}
	efi_hii_font_request request;
	efi_status status=efi_hii_font_request_read(state,info,&request);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_strings strings={0};
	efi_hii_string_package*package=NULL;
	char16*text=NULL;
	size_t units=0;
	efi_hii_font_catalog catalog={0};
	efi_hii_text_layout layout={0};
	efi_image_input image={0};
	uint8_t*coverage=NULL;
	efi_hii_font_text_result*result=NULL;
	if(id)status=efi_hii_font_string_resolve(state,args,&strings,&package,&text,&units);
	else status=efi_hii_font_text_read(state,args[2],&text,&units);
	if(status!=EFI_SUCCESS)goto done;
	if(id&&!info){
		efi_hii_string_entry*entry=efi_hii_string_resolve(package,(uint16_t)args[3]);
		efi_font_info*font=package->fonts[entry->font];
		if(font){
			request.size=font->size;
			request.style=font->style;
			size_t count=MIN(wcslen(font->name),ARRAY_SIZE(request.name)-1);
			memcpy(request.name,font->name,count*sizeof(char16));
			request.name[count]=0;
		}
	}
	if(column_address&&!efi_hii_output(state,column_address,units*sizeof(uintn_t))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	status=efi_hii_font_catalog_create(state,&catalog);
	if(status!=EFI_SUCCESS)goto done;
	status=efi_hii_text_prepare(&catalog,&request,text,units,package,flags,width,&layout);
	if(status!=EFI_SUCCESS)goto done;
	size_t margin=0;
	for(size_t i=0;i<layout.units;i++)if(layout.items[i].visible){
		int64_t left=layout.items[i].x+layout.items[i].glyph.cell.offset_x;
		if(left<0)margin=MAX(margin,MIN(x,(uintn_t)-left));
	}
	width=MAX(MIN(width+margin,layout.width+margin),1);
	height=MAX(MIN(height,layout.height),1);
	result=zalloc(sizeof(*result));
	if(!result){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	result->row_address=row_address;
	result->count_address=count_address;
	result->column_address=column_address;
	status=efi_hii_font_text_paint(&layout,&request,flags,width,height,margin,&image,&coverage,result);
	if(status!=EFI_SUCCESS)goto done;
	for(size_t i=0;i<result->units;i++)if(result->columns[i]!=UINTN_MAX)result->columns[i]+=x-margin;
	if(row_address&&result->count){
		status=efi_domain_allocate_pool(state->domain,efi_bs_data,result->count*sizeof(*result->rows),&result->pool);
		if(status!=EFI_SUCCESS)goto done;
	}
	/* Existing targets use the coverage mask even for opaque text to preserve clipped-out cells and rows. */
	uint32_t image_flags=target?EFI_HII_DRAW_FLAG_FORCE_TRANS:EFI_HII_DRAW_FLAG_FORCE_OPAQUE;
	if(flags&EFI_HII_DIRECT_TO_SCREEN)image_flags|=EFI_HII_DIRECT_TO_SCREEN;
	bool transferred=false;
	status=efi_hii_image_draw_masked(call,state,&image,coverage,image_flags,output,x-margin,y,efi_hii_font_text_complete,result,&transferred);
	if(transferred)result=NULL;
done:
	if(result)status=efi_hii_font_text_complete(state->domain,result,status);
	free(image.bitmap);
	free(coverage);
	free(text);
	efi_hii_text_layout_free(&layout);
	efi_hii_font_catalog_free(&catalog);
	efi_hii_strings_free(&strings);
	return status;
}
