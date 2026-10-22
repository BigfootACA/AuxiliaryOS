/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/font.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<misc/lv_fs_private.h>
#include<themes/lv_theme_private.h>
#include<string.h>

#if LV_USE_FREETYPE

#define AUX_LV_FONT_FACE_COUNT 3U

typedef struct aux_lv_font_faces{
	lv_font_t*primary;
	lv_font_t*cjk;
	lv_font_t*icons;
}aux_lv_font_faces;

extern const uint8_t aux_lv_font_cjk_ttf[];
extern const uint8_t aux_lv_font_cjk_ttf_end[];
extern const uint8_t aux_lv_font_icons_ttf[];
extern const uint8_t aux_lv_font_icons_ttf_end[];

/* Other sizes are made on first use, for the type scales a theme asks for. */
#define AUX_LV_FONT_SIZED_MAX 8U

typedef struct aux_lv_font_sized{
	uint32_t base;
	aux_lv_font_faces faces;
}aux_lv_font_sized;

/* The monospaced face, for text whose columns line up. */
#define AUX_LV_FONT_MONO_MAX 4U

extern const uint8_t aux_gui_font_liberation_mono_ttf[];
extern const size_t aux_gui_font_liberation_mono_ttf_size;

static aux_lv_font_faces aux_lv_faces[AUX_LV_FONT_FACE_COUNT];
static const uint32_t aux_lv_font_sizes[AUX_LV_FONT_FACE_COUNT]={14,16,20};
static aux_lv_font_sized aux_lv_sized[AUX_LV_FONT_SIZED_MAX];
static aux_lv_font_sized aux_lv_mono[AUX_LV_FONT_MONO_MAX];
static bool aux_lv_fonts_ready;

static lv_font_t*aux_lv_font_create(
	const uint8_t*data,const uint8_t*end,uint32_t size
){
	lv_fs_path_ex_t path;
	if(!data||!end||end<=data)return NULL;
	lv_fs_make_path_from_buffer(
		&path,LV_FS_MEMFS_LETTER,data,(uint32_t)(end-data)
	);
	return lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,size,
		LV_FREETYPE_FONT_STYLE_NORMAL
	);
}

static void aux_lv_font_faces_delete(aux_lv_font_faces*faces){
	if(faces->primary)lv_freetype_font_delete(faces->primary);
	if(faces->cjk)lv_freetype_font_delete(faces->cjk);
	if(faces->icons)lv_freetype_font_delete(faces->icons);
	*faces=(aux_lv_font_faces){0};
}

static void aux_lv_fonts_clear(void){
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		aux_lv_font_faces_delete(&aux_lv_faces[index]);
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++){
		aux_lv_font_faces_delete(&aux_lv_sized[index].faces);
		aux_lv_sized[index].base=0;
	}
	for(unsigned index=0;index<AUX_LV_FONT_MONO_MAX;index++){
		aux_lv_font_faces_delete(&aux_lv_mono[index].faces);
		aux_lv_mono[index].base=0;
	}
}

/* One size of a face, falling back to the CJK face and then the icons. */
static int aux_lv_font_faces_create_from(
	aux_lv_font_faces*faces,const uint8_t*data,size_t length,uint32_t base
){
	/* The faces are vector outlines: size them for the process ui dpi. */
	uint32_t size=shell_prefs_px(base);
	lv_fs_path_ex_t path;
	lv_fs_make_path_from_buffer(&path,LV_FS_MEMFS_LETTER,data,(uint32_t)length);
	faces->primary=lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
		size,LV_FREETYPE_FONT_STYLE_NORMAL
	);
	faces->cjk=aux_lv_font_create(aux_lv_font_cjk_ttf,aux_lv_font_cjk_ttf_end,size);
	faces->icons=aux_lv_font_create(aux_lv_font_icons_ttf,aux_lv_font_icons_ttf_end,size);
	if(!faces->primary||!faces->cjk||!faces->icons){
		aux_lv_font_faces_delete(faces);
		errno=ENOMEM;
		return -1;
	}
	faces->primary->fallback=faces->cjk;
	faces->cjk->fallback=faces->icons;
	return 0;
}

static int aux_lv_font_faces_create(aux_lv_font_faces*faces,uint32_t base){
	return aux_lv_font_faces_create_from(
		faces,aux_lv_font_liberation_sans_ttf,aux_lv_font_liberation_sans_ttf_size,base
	);
}

int aux_lv_fonts_init(void){
	if(aux_lv_fonts_ready)return 0;
	if(!aux_lv_font_liberation_sans_ttf_size){
		errno=EINVAL;
		return -1;
	}
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		if(aux_lv_font_faces_create(&aux_lv_faces[index],aux_lv_font_sizes[index])<0){
			aux_lv_fonts_clear();
			return -1;
		}
	aux_lv_fonts_ready=true;
	return 0;
}

const lv_font_t*aux_lv_font_px(uint32_t base_px){
	if(!base_px||aux_lv_fonts_init()<0)return LV_FONT_DEFAULT;
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		if(aux_lv_font_sizes[index]==base_px)return aux_lv_faces[index].primary;
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++){
		aux_lv_font_sized*sized=&aux_lv_sized[index];
		if(sized->base==base_px)return sized->faces.primary;
		if(sized->base)continue;
		if(aux_lv_font_faces_create(&sized->faces,base_px)<0)break;
		sized->base=base_px;
		return sized->faces.primary;
	}
	return aux_lv_font_normal();
}

const lv_font_t*aux_lv_font_mono_px(uint32_t base_px){
	if(!base_px||aux_lv_fonts_init()<0)return LV_FONT_DEFAULT;
	for(unsigned index=0;index<AUX_LV_FONT_MONO_MAX;index++){
		aux_lv_font_sized*sized=&aux_lv_mono[index];
		if(sized->base==base_px)return sized->faces.primary;
		if(sized->base)continue;
		if(aux_lv_font_faces_create_from(
			&sized->faces,aux_gui_font_liberation_mono_ttf,aux_gui_font_liberation_mono_ttf_size,base_px
		)<0)break;
		sized->base=base_px;
		return sized->faces.primary;
	}
	return aux_lv_font_px(base_px);
}

static bool aux_lv_font_is_stock(const lv_font_t*font){
	if(!font||font==LV_FONT_DEFAULT)return true;
#if LV_FONT_UNSCII_16
	if(font==&lv_font_unscii_16)return true;
#endif
	return false;
}

static void aux_lv_fonts_apply_obj(lv_obj_t*obj){
	uint32_t index,count;
	const lv_font_t*font;
	if(!obj)return;
	font=lv_obj_get_style_text_font(obj,0);
	if(aux_lv_font_is_stock(font))lv_obj_set_style_text_font(obj,aux_lv_font_normal(),0);
	count=lv_obj_get_child_count(obj);
	for(index=0;index<count;index++)aux_lv_fonts_apply_obj(lv_obj_get_child(obj,index));
}

void aux_lv_fonts_apply(lv_display_t*display){
	lv_theme_t*theme;
	const lv_font_t*font;
	lv_obj_t*screen;
	if(!display)return;
	if(aux_lv_fonts_init()<0)return;
	font=aux_lv_font_normal();
	theme=lv_display_get_theme(display);
	screen=lv_display_get_screen_active(display);
#if LV_USE_THEME_DEFAULT
	lv_color_t primary=theme?theme->color_primary:lv_palette_main(LV_PALETTE_BLUE);
	lv_color_t secondary=theme?theme->color_secondary:lv_palette_main(LV_PALETTE_GREY);
	bool dark=theme?(theme->flags&1U)!=0:true;
	(void)lv_theme_default_init(display,primary,secondary,dark,font);
	theme=lv_display_get_theme(display);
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
	return aux_lv_faces[0].primary?aux_lv_faces[0].primary:LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_normal(void){
	return aux_lv_faces[1].primary?aux_lv_faces[1].primary:LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_large(void){
	return aux_lv_faces[2].primary?aux_lv_faces[2].primary:LV_FONT_DEFAULT;
}

#else /* !LV_USE_FREETYPE */

int aux_lv_fonts_init(void){
	return 0;
}

void aux_lv_fonts_apply(lv_display_t*display){
	(void)display;
}

const lv_font_t*aux_lv_font_px(uint32_t base_px){
	(void)base_px;
	return LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_mono_px(uint32_t base_px){
	(void)base_px;
	return LV_FONT_DEFAULT;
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
	if(!label)return;
	if(!font)font=aux_lv_font_normal();
	lv_obj_set_style_text_font(label,font,0);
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
		if(child&&lv_obj_check_type(child,&lv_label_class)){
			lv_obj_set_style_text_font(child,aux_lv_font_normal(),0);
			lv_label_set_long_mode(child,LV_LABEL_LONG_CLIP);
		}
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
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
){
	uint32_t rgb;
	int32_t pen=x;
	int32_t baseline;
	size_t offset=0,length;
	if(!fb||!font||!text||!fb_w||!fb_h||fb_stride<fb_w)return;
	length=strlen(text);
	rgb=lv_color_to_u32(color);
	baseline=y+(int32_t)(font->line_height-font->base_line);
	for(unsigned chars=0;chars<256U&&offset<length;chars++){
		size_t used;
		uint32_t uni;
		lv_font_glyph_dsc_t glyph;
		const lv_draw_buf_t*buf;
		int32_t gx,gy;
		int32_t advance;
		uint32_t row,col;
		if(gui_utf8_decode(text+offset,length-offset,&used,&uni)<0){
			offset++;
			continue;
		}
		offset+=used;
		if(!lv_font_get_glyph_dsc(font,&glyph,uni,0)){
			pen+=(int32_t)font->line_height/3;
			continue;
		}
		advance=(int32_t)glyph.adv_w;
		if(glyph.box_w>128U||glyph.box_h>128U){
			lv_font_glyph_release_draw_data(&glyph);
			pen+=advance;
			continue;
		}
		gx=pen+glyph.ofs_x;
		gy=baseline-(int32_t)glyph.box_h-glyph.ofs_y;
		buf=(const lv_draw_buf_t*)lv_font_get_glyph_bitmap(&glyph,NULL);
		if(buf&&buf->data&&glyph.box_w&&glyph.box_h&&
			buf->header.stride>=glyph.box_w){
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
					fb[(size_t)(uint32_t)py*fb_stride+(uint32_t)px]=aux_lv_blend_bgra(
						fb[(size_t)(uint32_t)py*fb_stride+(uint32_t)px],cover,r,g,b
					);
				}
			}
		}
		lv_font_glyph_release_draw_data(&glyph);
		pen+=advance;
	}
}

void aux_lv_blit_ttf_text(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
){
	aux_lv_blit_ttf_text_stride(
		fb,fb_w,fb_h,fb_w,x,y,font,text,color
	);
}

void aux_lv_blit_ttf_text_stride(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
){
	if(!font)font=aux_lv_font_normal();
	aux_lv_blit_ttf_line(fb,fb_w,fb_h,fb_stride,x,y,font,text,color);
}

static uint32_t aux_lv_isqrt(uint32_t value){
	uint32_t root=0;
	while((root+1U)*(root+1U)<=value)root++;
	return root;
}

void aux_lv_blit_round_rect(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,
	int32_t x,int32_t y,uint32_t width,uint32_t height,uint32_t radius,
	uint32_t pixel
){
	uint32_t limit=width<height?width/2U:height/2U;
	if(!fb||!width||!height)return;
	if(radius>limit)radius=limit;
	for(uint32_t row=0;row<height;row++){
		int32_t py=y+(int32_t)row;
		uint32_t inset=0,distance=0;
		if(py<0||(uint32_t)py>=fb_h)continue;
		if(row<radius)distance=radius-1U-row;
		else if(row>=height-radius)distance=row-(height-radius);
		if(distance)inset=radius-aux_lv_isqrt(radius*radius-distance*distance);
		for(uint32_t column=inset;column<width-inset;column++){
			int32_t px=x+(int32_t)column;
			if(px<0||(uint32_t)px>=fb_w)continue;
			fb[(size_t)(uint32_t)py*fb_w+(uint32_t)px]=pixel;
		}
	}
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
				fb,fb_w,fb_h,fb_w,box.x1,box.y1,aux_lv_font_normal(),text,
				lv_obj_get_style_text_color(obj,0)
			);
		}
	}
	count=lv_obj_get_child_count(obj);
	if(count>64U)count=64U;
	for(index=0;index<count;index++)
		aux_lv_blit_ttf_obj_tree(fb,fb_w,fb_h,lv_obj_get_child(obj,index));
}
