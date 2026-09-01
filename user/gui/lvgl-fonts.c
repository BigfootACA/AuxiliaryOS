/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/i18n.h>
#include<errno.h>
#include<misc/lv_fs_private.h>
#include<themes/lv_theme_private.h>

#if LV_USE_FREETYPE

static lv_font_t*aux_lv_face_small;
static lv_font_t*aux_lv_face_normal;
static lv_font_t*aux_lv_face_large;
static bool aux_lv_fonts_ready;

int aux_lv_fonts_init(void){
	lv_fs_path_ex_t path;
	if(aux_lv_fonts_ready)return 0;
	if(!aux_lv_font_liberation_sans_ttf_size){
		errno=EINVAL;
		return -1;
	}
	lv_fs_make_path_from_buffer(
		&path,LV_FS_MEMFS_LETTER,
		aux_lv_font_liberation_sans_ttf,(uint32_t)aux_lv_font_liberation_sans_ttf_size
	);
	aux_lv_face_small=lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,14,
		LV_FREETYPE_FONT_STYLE_NORMAL
	);
	aux_lv_face_normal=lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,16,
		LV_FREETYPE_FONT_STYLE_NORMAL
	);
	aux_lv_face_large=lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,20,
		LV_FREETYPE_FONT_STYLE_NORMAL
	);
	if(!aux_lv_face_small||!aux_lv_face_normal||!aux_lv_face_large){
		if(aux_lv_face_small)lv_freetype_font_delete(aux_lv_face_small);
		if(aux_lv_face_normal)lv_freetype_font_delete(aux_lv_face_normal);
		if(aux_lv_face_large)lv_freetype_font_delete(aux_lv_face_large);
		aux_lv_face_small=NULL;
		aux_lv_face_normal=NULL;
		aux_lv_face_large=NULL;
		errno=ENOMEM;
		return -1;
	}
	aux_lv_fonts_ready=true;
	return 0;
}

static void aux_lv_fonts_bind_cjk_fallback(void){
#if LV_FONT_SIMSUN_16_CJK
	const char*locale=gui_i18n_get_locale();
	const lv_font_t*fallback=NULL;
	if(locale&&locale[0]=='z'&&locale[1]=='h')fallback=&lv_font_simsun_16_cjk;
	/* Keep Liberation as the primary face so Latin metrics/layout stay stable.
	 * SimSun is only consulted for missing glyphs (CJK). */
	if(aux_lv_face_small)aux_lv_face_small->fallback=fallback;
	if(aux_lv_face_normal)aux_lv_face_normal->fallback=fallback;
	if(aux_lv_face_large)aux_lv_face_large->fallback=fallback;
#else
	(void)0;
#endif
}

static bool aux_lv_font_is_stock(const lv_font_t*font){
	if(!font||font==LV_FONT_DEFAULT)return true;
#if LV_FONT_UNSCII_16
	if(font==&lv_font_unscii_16)return true;
#endif
	return false;
}

static bool aux_lv_obj_is_textarea(const lv_obj_t*obj){
#if LV_USE_TEXTAREA
	return obj&&lv_obj_check_type(obj,&lv_textarea_class);
#else
	(void)obj;
	return false;
#endif
}

static bool aux_lv_tree_has_textarea(lv_obj_t*obj){
	uint32_t index,count;
	if(!obj)return false;
	if(aux_lv_obj_is_textarea(obj))return true;
	count=lv_obj_get_child_count(obj);
	for(index=0;index<count;index++)
		if(aux_lv_tree_has_textarea(lv_obj_get_child(obj,index)))return true;
	return false;
}

static void aux_lv_fonts_apply_obj(lv_obj_t*obj){
	uint32_t index,count;
	const lv_font_t*font;
	if(!obj)return;
	if(aux_lv_obj_is_textarea(obj))return;
	font=lv_obj_get_style_text_font(obj,0);
	if(aux_lv_font_is_stock(font))lv_obj_set_style_text_font(obj,aux_lv_font_normal(),0);
	count=lv_obj_get_child_count(obj);
	for(index=0;index<count;index++)aux_lv_fonts_apply_obj(lv_obj_get_child(obj,index));
}

void aux_lv_fonts_apply(lv_display_t*display){
	lv_theme_t*theme;
	const lv_font_t*font;
	lv_obj_t*screen;
	bool has_textarea;
	if(!display)return;
	if(aux_lv_fonts_init()<0)return;
	aux_lv_fonts_bind_cjk_fallback();
	font=aux_lv_font_normal();
	theme=lv_display_get_theme(display);
	screen=lv_display_get_screen_active(display);
	has_textarea=aux_lv_tree_has_textarea(screen)||
		aux_lv_tree_has_textarea(lv_display_get_layer_top(display))||
		aux_lv_tree_has_textarea(lv_display_get_layer_sys(display));
#if LV_USE_THEME_DEFAULT
	/*
	 * Re-init bakes the FreeType face into every class style, including textarea.
	 * That path hangs (1011). Skip the rebake when a textarea already exists
	 * and only patch individual non-textarea widgets.
	 */
	if(!has_textarea){
		lv_color_t primary=theme?theme->color_primary:lv_palette_main(LV_PALETTE_BLUE);
		lv_color_t secondary=theme?theme->color_secondary:lv_palette_main(LV_PALETTE_GREY);
		bool dark=theme?(theme->flags&1U)!=0:true;
		(void)lv_theme_default_init(display,primary,secondary,dark,font);
		theme=lv_display_get_theme(display);
	}
#endif
	if(theme){
		theme->font_small=aux_lv_font_small();
		theme->font_normal=font;
		theme->font_large=aux_lv_font_large();
	}
	aux_lv_fonts_apply_obj(screen);
	aux_lv_fonts_apply_obj(lv_display_get_layer_top(display));
	aux_lv_fonts_apply_obj(lv_display_get_layer_sys(display));
}

const lv_font_t*aux_lv_font_small(void){
	return aux_lv_face_small?aux_lv_face_small:LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_normal(void){
	return aux_lv_face_normal?aux_lv_face_normal:LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_large(void){
	return aux_lv_face_large?aux_lv_face_large:LV_FONT_DEFAULT;
}

#else /* !LV_USE_FREETYPE */

int aux_lv_fonts_init(void){
	return 0;
}

void aux_lv_fonts_apply(lv_display_t*display){
	(void)display;
}

const lv_font_t*aux_lv_font_small(void){
	return LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_normal(void){
	return LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_large(void){
	return LV_FONT_DEFAULT;
}

#endif /* LV_USE_FREETYPE */

void aux_lv_label_setup_ttf(
	lv_obj_t*label,const lv_font_t*font,int32_t width,const char*text
){
	(void)font;
	if(!label)return;
	lv_label_set_long_mode(label,LV_LABEL_LONG_CLIP);
	if(width>0)lv_obj_set_width(label,width);
	lv_label_set_text(label,text?text:"");
}

void aux_lv_list_button_use_ttf(lv_obj_t*button){
	uint32_t index,count;
	if(!button)return;
	count=lv_obj_get_child_count(button);
	for(index=0;index<count;index++){
		lv_obj_t*child=lv_obj_get_child(button,index);
		if(child&&lv_obj_check_type(child,&lv_label_class))
			lv_label_set_long_mode(child,LV_LABEL_LONG_CLIP);
	}
}

static uint32_t aux_lv_blend_bgra(uint32_t dst,uint8_t cover,uint8_t r,uint8_t g,uint8_t b){
	uint8_t db=(uint8_t)(dst&0xffU);
	uint8_t dg=(uint8_t)((dst>>8)&0xffU);
	uint8_t dr=(uint8_t)((dst>>16)&0xffU);
	uint8_t da=(uint8_t)((dst>>24)&0xffU);
	uint8_t nb=(uint8_t)((db*(255U-cover)+b*cover)/255U);
	uint8_t ng=(uint8_t)((dg*(255U-cover)+g*cover)/255U);
	uint8_t nr=(uint8_t)((dr*(255U-cover)+r*cover)/255U);
	return ((uint32_t)da<<24)|((uint32_t)nr<<16)|((uint32_t)ng<<8)|nb;
}

static void aux_lv_blit_ttf_line(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
){
	uint32_t rgb;
	int32_t pen=x;
	int32_t baseline;
	if(!fb||!font||!text||!fb_w||!fb_h)return;
	rgb=lv_color_to_u32(color);
	baseline=y+(int32_t)(font->line_height-font->base_line);
	for(unsigned chars=0;chars<256U&&*text;chars++){
		uint32_t uni=(unsigned char)*text;
		lv_font_glyph_dsc_t glyph;
		const lv_draw_buf_t*buf;
		int32_t gx,gy;
		uint32_t row,col;
		text++;
		if(uni>=0x80U)continue;
		if(!lv_font_get_glyph_dsc(font,&glyph,uni,0)){
			pen+=(int32_t)font->line_height/3;
			continue;
		}
		if(glyph.box_w>128U||glyph.box_h>128U){
			pen+=(int32_t)glyph.adv_w;
			continue;
		}
		gx=pen+glyph.ofs_x;
		gy=baseline-(int32_t)glyph.box_h-glyph.ofs_y;
		buf=(const lv_draw_buf_t*)lv_font_get_glyph_bitmap(&glyph,NULL);
		if(buf&&buf->data&&glyph.box_w&&glyph.box_h){
			const uint8_t*mask=buf->data;
			uint32_t stride=buf->header.stride;
			uint8_t r=(uint8_t)((rgb>>16)&0xffU);
			uint8_t g=(uint8_t)((rgb>>8)&0xffU);
			uint8_t b=(uint8_t)(rgb&0xffU);
			for(row=0;row<glyph.box_h;row++){
				int32_t py=gy+(int32_t)row;
				if(py<0||(uint32_t)py>=fb_h)continue;
				for(col=0;col<glyph.box_w;col++){
					int32_t px=gx+(int32_t)col;
					uint8_t cover;
					if(px<0||(uint32_t)px>=fb_w)continue;
					cover=mask[row*stride+col];
					if(!cover)continue;
					fb[(uint32_t)py*fb_w+(uint32_t)px]=aux_lv_blend_bgra(
						fb[(uint32_t)py*fb_w+(uint32_t)px],cover,r,g,b
					);
				}
			}
		}
		lv_font_glyph_release_draw_data(&glyph);
		pen+=(int32_t)glyph.adv_w;
	}
}

void aux_lv_blit_ttf_text(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
){
	if(!font)font=aux_lv_font_normal();
	aux_lv_blit_ttf_line(fb,fb_w,fb_h,x,y,font,text,color);
}

void aux_lv_blit_ttf_obj_tree(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,lv_obj_t*obj
){
	uint32_t index,count;
	const char*text;
	if(!fb||!obj)return;
	if(lv_obj_check_type(obj,&lv_label_class)){
		lv_area_t box;
		text=lv_label_get_text(obj);
		if(text&&text[0]){
			lv_obj_get_coords(obj,&box);
			aux_lv_blit_ttf_line(
				fb,fb_w,fb_h,box.x1,box.y1,aux_lv_font_normal(),text,
				lv_obj_get_style_text_color(obj,0)
			);
		}
	}
	count=lv_obj_get_child_count(obj);
	if(count>64U)count=64U;
	for(index=0;index<count;index++)
		aux_lv_blit_ttf_obj_tree(fb,fb_w,fb_h,lv_obj_get_child(obj,index));
}
