/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/font.h>
#include<gui/i18n.h>
#include<errno.h>
#include<font/lv_font_fmt_txt.h>
#include<lvgl.h>

#define GUI_I18N_FONT_WIDTH 12U
#define GUI_I18N_FONT_HEIGHT 16U

static unsigned gui_i18n_font_alpha(
	const lv_font_fmt_txt_dsc_t*font,
	const lv_font_fmt_txt_glyph_dsc_t*glyph,unsigned x,unsigned y
){
	uint64_t pixel=(uint64_t)y*glyph->box_w+x;
	unsigned bit=(unsigned)(pixel*font->bpp);
	unsigned shift=8U-font->bpp-(bit&7U);
	unsigned mask=(1U<<font->bpp)-1U;
	return (font->glyph_bitmap[glyph->bitmap_index+bit/8U]>>shift)&mask;
}

static int gui_i18n_font_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
){
	const lv_font_t*source=&lv_font_simsun_16_cjk;
	const lv_font_fmt_txt_dsc_t*description=source->dsc;
	const lv_font_fmt_txt_glyph_dsc_t*glyph;
	lv_font_glyph_dsc_t resolved={0};
	unsigned glyph_width,glyph_height,source_width,source_height;
	int left,top;
	(void)font;
	if(code<0x2e80){
		const gui_font*latin=gui_font_builtin();
		int result=gui_font_rasterize(latin,code,raster,storage,storage_size);
		if(result==0&&latin->advance<GUI_I18N_FONT_WIDTH)
			raster->x+=(int16_t)((GUI_I18N_FONT_WIDTH-latin->advance)/2U);
		return result;
	}
	if(!raster||!storage){errno=EINVAL;return -1;}
	if(storage_size<GUI_I18N_FONT_WIDTH*GUI_I18N_FONT_HEIGHT){errno=ENOSPC;return -1;}
	for(unsigned index=0;index<GUI_I18N_FONT_WIDTH*GUI_I18N_FONT_HEIGHT;index++)storage[index]=0;
	if(!description||!description->glyph_dsc||!description->glyph_bitmap||
		!source->get_glyph_dsc){errno=EINVAL;return -1;}
	if(!source->get_glyph_dsc(source,&resolved,code,0)&&
		!source->get_glyph_dsc(source,&resolved,'?',0)){errno=ENOENT;return -1;}
	glyph=&description->glyph_dsc[resolved.gid.index];
	*raster=(gui_font_raster){
		.coverage=storage,
		.stride=GUI_I18N_FONT_WIDTH,
		.width=GUI_I18N_FONT_WIDTH,
		.height=GUI_I18N_FONT_HEIGHT,
	};
	if(!glyph->box_w||!glyph->box_h)return 0;
	if(description->bitmap_format!=LV_FONT_FMT_TXT_PLAIN||
		(description->bpp!=1&&description->bpp!=2&&description->bpp!=4&&description->bpp!=8)){
		errno=ENOTSUP;
		return -1;
	}
	if(source->line_height<=source->base_line){errno=EINVAL;return -1;}
	glyph_width=(unsigned)glyph->box_w;
	glyph_height=(unsigned)glyph->box_h;
	source_width=(unsigned)(source->line_height-source->base_line);
	source_height=(unsigned)source->line_height;
	if(!source_width||!source_height){errno=EINVAL;return -1;}
	left=(int)glyph->ofs_x;
	top=(int)source_height-source->base_line-(int)glyph_height-(int)glyph->ofs_y;
	for(unsigned row=0;row<GUI_I18N_FONT_HEIGHT;row++){
		unsigned y0=row*source_height/GUI_I18N_FONT_HEIGHT;
		unsigned y1=(row+1U)*source_height/GUI_I18N_FONT_HEIGHT;
		if(y1<=y0)y1=y0+1U;
		for(unsigned column=0;column<GUI_I18N_FONT_WIDTH;column++){
			unsigned x0=column*source_width/GUI_I18N_FONT_WIDTH;
			unsigned x1=(column+1U)*source_width/GUI_I18N_FONT_WIDTH;
			unsigned maximum=0;
			if(x1<=x0)x1=x0+1U;
			for(unsigned y=y0;y<y1;y++)for(unsigned x=x0;x<x1;x++){
				int glyph_x=(int)x-left,glyph_y=(int)y-top;
				unsigned alpha;
				if(glyph_x<0||glyph_y<0||glyph_x>=(int)glyph_width||
					glyph_y>=(int)glyph_height)continue;
				alpha=gui_i18n_font_alpha(description,glyph,(unsigned)glyph_x,(unsigned)glyph_y);
				if(alpha>maximum)maximum=alpha;
			}
			storage[row*GUI_I18N_FONT_WIDTH+column]=
				(uint8_t)((maximum*255U)/((1U<<description->bpp)-1U));
		}
	}
	return 0;
}

static const gui_font gui_cjk_font={
	.glyph_width=GUI_I18N_FONT_WIDTH,
	.glyph_height=GUI_I18N_FONT_HEIGHT,
	.advance=GUI_I18N_FONT_WIDTH,
	.line_gap=2,
	.rasterize=gui_i18n_font_rasterize,
};

const gui_font*gui_font_i18n(void){
	const char*locale=gui_i18n_get_locale();
	if(locale&&locale[0]=='z'&&locale[1]=='h')return &gui_cjk_font;
	return gui_font_builtin();
}
