/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-render-private.h"

void efi_hii_text_layout_free(efi_hii_text_layout*layout){
	if(layout->items)for(size_t i=0;i<layout->units;i++)free(layout->items[i].glyph.coverage);
	free(layout->items);
	free(layout->rows);
	memzero(layout,sizeof(*layout));
}

static bool control(efi_hii_font_request*request,uint16_t character,const efi_hii_string_package*package){
	if(character>=EFI_HII_CONTROL_FONT_BASE&&character<=EFI_HII_CONTROL_FONT_BASE+255){
		unsigned id=character-EFI_HII_CONTROL_FONT_BASE;
		if(package&&package->fonts[id]){
			efi_font_info*font=package->fonts[id];
			request->style=font->style;
			request->size=font->size;
			size_t units=MIN(wcslen(font->name),ARRAY_SIZE(request->name)-1);
			memcpy(request->name,font->name,units*sizeof(char16));
			request->name[units]=0;
		}
		return true;
	}
	if(character>=EFI_HII_CONTROL_SIZE_BASE&&character<=EFI_HII_CONTROL_SIZE_BASE+255){
		request->size=(character-EFI_HII_CONTROL_SIZE_BASE+1)/2;
		request->mask|=EFI_FONT_INFO_RESIZE;
		return true;
	}
	if(character>=EFI_HII_CONTROL_STYLE_BASE+0x20&&character<=EFI_HII_CONTROL_STYLE_BASE+0x2b){
		static const unsigned styles[]={EFI_HII_FONT_STYLE_BOLD,EFI_HII_FONT_STYLE_ITALIC,EFI_HII_FONT_STYLE_UNDERLINE,
			EFI_HII_FONT_STYLE_EMBOSS,EFI_HII_FONT_STYLE_SHADOW,EFI_HII_FONT_STYLE_DBL_UNDER};
		unsigned value=character-EFI_HII_CONTROL_STYLE_BASE-0x20;
		if(!(value&1))request->style|=styles[value/2];
		else request->style&=~styles[value/2];
		request->mask|=EFI_FONT_INFO_RESTYLE;
		return true;
	}
	return false;
}

static void row_metrics(efi_hii_text_layout*layout,size_t start,size_t end,size_t default_height){
	efi_hii_text_row*row=&layout->rows[layout->row_count++];
	row->start=start;
	row->end=end;
	row->ascent=default_height;
	int64_t x=0;
	for(size_t i=start;i<end;i++){
		efi_hii_text_item*item=layout->items+i;
		item->x=x;
		item->row=layout->row_count-1;
		if(!item->visible)continue;
		efi_hii_glyph_info*cell=&item->glyph.cell;
		row->ascent=MAX(row->ascent,(int64_t)cell->height+cell->offset_y);
		row->descent=MAX(row->descent,-(int64_t)cell->offset_y);
		row->width=MAX(row->width,x+cell->offset_x+cell->width);
		x+=cell->advance_x;
		row->width=MAX(row->width,x);
	}
	row->y=layout->height;
	layout->height+=row->ascent+row->descent;
	layout->width=MAX(layout->width,MAX(row->width,0));
}

efi_status efi_hii_text_prepare(
	const efi_hii_font_catalog*catalog,const efi_hii_font_request*initial,const char16*text,size_t units,
	const efi_hii_string_package*package,uint32_t flags,size_t width,efi_hii_text_layout*layout
){
	memzero(layout,sizeof(*layout));
	if(units>EFI_HII_TEXT_UNIT_LIMIT)return EFI_OUT_OF_RESOURCES;
	layout->items=calloc(MAX(units,1),sizeof(*layout->items));
	layout->rows=calloc(units+1,sizeof(*layout->rows));
	if(!layout->items||!layout->rows)return EFI_OUT_OF_RESOURCES;
	layout->units=units;
	efi_hii_font_request request=*initial;
	size_t memory=0;
	for(size_t i=0;i<units;i++){
		efi_hii_text_item*item=layout->items+i;
		uint16_t character=text[i];
		if(control(&request,character,package))continue;
		if(character=='\r'||character=='\n'||character=='\f'||character==0x2028||character==0x2029){
			item->line_break=!(flags&EFI_HII_IGNORE_LINE_BREAK)&&!(character=='\n'&&i&&text[i-1]=='\r');
			continue;
		}
		item->opportunity=character==' '||character=='-'||character==0x200b||character==0x2010;
		if(character==0x200b)continue;
		efi_status status=efi_hii_font_render_glyph(catalog,&request,character,!(flags&EFI_HII_IGNORE_IF_NO_GLYPH),&item->glyph);
		if(status==EFI_NOT_FOUND&&(flags&EFI_HII_IGNORE_IF_NO_GLYPH))continue;
		if(status!=EFI_SUCCESS)return status;
		memory+=(size_t)item->glyph.cell.width*item->glyph.cell.height;
		if(memory>EFI_HII_FONT_METADATA_LIMIT)return EFI_OUT_OF_RESOURCES;
		item->foreground=request.foreground;
		item->background=request.background;
		item->visible=true;
	}
	size_t start=0;
	while(start<units){
		size_t end=start,last_break=SIZE_MAX;
		int64_t x=0;
		for(;end<units;end++){
			efi_hii_text_item*item=layout->items+end;
			if(item->line_break)break;
			if(item->visible){
				int64_t right=x+item->glyph.cell.offset_x+item->glyph.cell.width;
				if((flags&EFI_HII_OUT_FLAG_WRAP)&&right>(int64_t)width&&last_break!=SIZE_MAX&&last_break>start){
					end=last_break;
					break;
				}
				x+=item->glyph.cell.advance_x;
			}
			if(item->opportunity)last_break=end+1;
		}
		row_metrics(layout,start,end,MAX(initial->size,1));
		if(end<units&&layout->items[end].line_break)start=end+1;
		else start=end;
	}
	if(!layout->row_count)row_metrics(layout,0,0,MAX(initial->size,1));
	if(layout->width>UINT16_MAX||layout->height>UINT16_MAX)return EFI_OUT_OF_RESOURCES;
	return EFI_SUCCESS;
}
