/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<stdint.h>
#include<unistd.h>
#include<misc/lv_fs_private.h>
#include<font/lv_font_fmt_txt.h>
#include<themes/lv_theme_private.h>

#if LV_USE_FREETYPE

#include<display/lv_display_private.h>
#include<core/lv_obj_private.h>
#include<core/lv_obj_style_private.h>
#include"lvgl-material-private.h"

#define AUX_LV_FONT_FACE_COUNT 3U
#define AUX_LV_FONT_PATH_MAX 256U
#define AUX_LV_FONT_FS_LETTER 'F'

typedef struct aux_lv_font_faces{
	lv_font_t*primary;
	lv_font_t*cjk;
	lv_font_t*cjk_extra;
	lv_font_t*icons;
	uint32_t size;
	bool cjk_tried;
	bool cjk_extra_tried;
	bool icons_tried;
	char cjk_extra_path[AUX_LV_FONT_PATH_MAX];
	lv_font_t cjk_loader;
	lv_font_t cjk_extra_loader;
	lv_font_t icons_loader;
}aux_lv_font_faces;

/*
 * All of GB2312, for text from outside such as Wi-Fi SSIDs. It is too big to
 * embed, so an image may install it; FreeType reads it through a read-only
 * LVGL file driver, so only the glyphs in use are read and a file truncated
 * later only fails those glyphs.
 */

/* The handle is the descriptor plus one, so that descriptor 0 is not NULL. */
static void*aux_lv_font_fs_open(lv_fs_drv_t*drv,const char*path,lv_fs_mode_t mode){
	(void)drv;
	if(mode!=LV_FS_MODE_RD)return NULL;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	return fd<0?NULL:(void*)((intptr_t)fd+1);
}

static int aux_lv_font_fs_fd(void*file){
	return (int)((intptr_t)file-1);
}

static lv_fs_res_t aux_lv_font_fs_close(lv_fs_drv_t*drv,void*file){
	(void)drv;
	return close(aux_lv_font_fs_fd(file))?LV_FS_RES_UNKNOWN:LV_FS_RES_OK;
}

static lv_fs_res_t aux_lv_font_fs_read(
	lv_fs_drv_t*drv,void*file,void*buffer,uint32_t length,uint32_t*done
){
	(void)drv;
	ssize_t r=read(aux_lv_font_fs_fd(file),buffer,length);
	*done=r>0?(uint32_t)r:0;
	return r<0?LV_FS_RES_UNKNOWN:LV_FS_RES_OK;
}

static lv_fs_res_t aux_lv_font_fs_seek(lv_fs_drv_t*drv,void*file,uint32_t position,lv_fs_whence_t whence){
	(void)drv;
	int from=whence==LV_FS_SEEK_END?SEEK_END:whence==LV_FS_SEEK_CUR?SEEK_CUR:SEEK_SET;
	return lseek(aux_lv_font_fs_fd(file),(off_t)position,from)<0?LV_FS_RES_UNKNOWN:LV_FS_RES_OK;
}

static lv_fs_res_t aux_lv_font_fs_tell(lv_fs_drv_t*drv,void*file,uint32_t*position){
	(void)drv;
	off_t at=lseek(aux_lv_font_fs_fd(file),0,SEEK_CUR);
	if(at<0||at>UINT32_MAX)return LV_FS_RES_UNKNOWN;
	*position=(uint32_t)at;
	return LV_FS_RES_OK;
}

static void aux_lv_font_fs_register(void){
	static lv_fs_drv_t driver;
	static bool registered;
	if(registered)return;
	lv_fs_drv_init(&driver);
	driver.letter=AUX_LV_FONT_FS_LETTER;
	driver.open_cb=aux_lv_font_fs_open;
	driver.close_cb=aux_lv_font_fs_close;
	driver.read_cb=aux_lv_font_fs_read;
	driver.seek_cb=aux_lv_font_fs_seek;
	driver.tell_cb=aux_lv_font_fs_tell;
	lv_fs_drv_register(&driver);
	registered=true;
}
static char aux_lv_cjk_extra_path[AUX_LV_FONT_PATH_MAX]=AUX_LV_FONT_CJK_EXTRA_PATH;

void aux_lv_font_set_cjk_extra_path(const char*path){
	if(!path)path=AUX_LV_FONT_CJK_EXTRA_PATH;
	/* A path that does not fit names no face rather than a truncated one. */
	if(strlcpy(aux_lv_cjk_extra_path,path,sizeof(aux_lv_cjk_extra_path))>=sizeof(aux_lv_cjk_extra_path))
		aux_lv_cjk_extra_path[0]=0;
}

/* NULL without a usable file; the font then ends at the embedded subset. */
static lv_font_t*aux_lv_cjk_extra_create(const char*extra_path,uint32_t size){
	char path[AUX_LV_FONT_PATH_MAX+2U];
	if(!extra_path||!extra_path[0]||access(extra_path,R_OK))return NULL;
	if(snprintf(path,sizeof(path),"%c:%s",AUX_LV_FONT_FS_LETTER,extra_path)>=(int)sizeof(path))
		return NULL;
	aux_lv_font_fs_register();
	return lv_freetype_font_create(
		path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,size,LV_FREETYPE_FONT_STYLE_NORMAL
	);
}

extern const uint8_t aux_lv_font_cjk_ttf[];
extern const uint8_t aux_lv_font_cjk_ttf_end[];
extern const uint8_t aux_lv_font_icons_ttf[];
extern const uint8_t aux_lv_font_icons_ttf_end[];

/* Other sizes are made on first use, for the type scales a theme asks for. */
#define AUX_LV_FONT_SIZED_MAX 8U

typedef struct aux_lv_font_sized{
	uint32_t base;
	/* Users that give it back, and whether there are others. */
	unsigned refs;
	bool shared;
	aux_lv_font_faces faces;
}aux_lv_font_sized;

/* The monospaced face, for text whose columns line up. */
#define AUX_LV_FONT_MONO_MAX 4U

extern const uint8_t aux_gui_font_liberation_mono_ttf[];
extern const size_t aux_gui_font_liberation_mono_ttf_size;

typedef struct aux_lv_font_bank{
	aux_lv_font_faces faces[AUX_LV_FONT_FACE_COUNT];
	aux_lv_font_sized sized[AUX_LV_FONT_SIZED_MAX];
	aux_lv_font_sized mono[AUX_LV_FONT_MONO_MAX];
}aux_lv_font_bank;

static aux_lv_font_bank*aux_lv_font_bank_current;
#define aux_lv_faces (aux_lv_font_bank_current->faces)
#define aux_lv_sized (aux_lv_font_bank_current->sized)
#define aux_lv_mono (aux_lv_font_bank_current->mono)
static const uint32_t aux_lv_font_sizes[AUX_LV_FONT_FACE_COUNT]={14,16,20};
static bool aux_lv_fonts_ready;
static uint32_t aux_lv_fonts_dpi;
static unsigned aux_lv_font_freed;
static void aux_lv_fonts_apply_obj(lv_obj_t*obj);
static void aux_lv_fonts_apply_display(lv_display_t*display);

static const void*(*aux_lv_ft_bitmap_cb)(lv_font_glyph_dsc_t*,lv_draw_buf_t*);

bool aux_lv_font_bitmap_immutable(const lv_font_t*font){
	if(!font||!font->get_glyph_bitmap)return false;
	return font->get_glyph_bitmap==lv_font_get_bitmap_fmt_txt||
		(aux_lv_ft_bitmap_cb&&font->get_glyph_bitmap==aux_lv_ft_bitmap_cb);
}

static lv_font_t*aux_lv_font_create(
	const uint8_t*data,const uint8_t*end,uint32_t size
){
	lv_fs_path_ex_t path;
	lv_font_t*font;
	if(!data||!end||end<=data)return NULL;
	lv_fs_make_path_from_buffer(
		&path,LV_FS_MEMFS_LETTER,data,(uint32_t)(end-data)
	);
	font=lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,size,
		LV_FREETYPE_FONT_STYLE_NORMAL
	);
	if(font&&!aux_lv_ft_bitmap_cb)aux_lv_ft_bitmap_cb=font->get_glyph_bitmap;
	return font;
}

static void aux_lv_font_faces_delete(aux_lv_font_faces*faces){
	aux_lv_font_freed++;
	if(faces->primary)lv_freetype_font_delete(faces->primary);
	if(faces->cjk)lv_freetype_font_delete(faces->cjk);
	if(faces->cjk_extra)lv_freetype_font_delete(faces->cjk_extra);
	if(faces->icons)lv_freetype_font_delete(faces->icons);
	*faces=(aux_lv_font_faces){0};
}

static void aux_lv_font_bank_clear(aux_lv_font_bank*bank){
	if(!bank)return;
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		aux_lv_font_faces_delete(&bank->faces[index]);
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++){
		aux_lv_font_faces_delete(&bank->sized[index].faces);
		bank->sized[index].base=0;
	}
	for(unsigned index=0;index<AUX_LV_FONT_MONO_MAX;index++){
		aux_lv_font_faces_delete(&bank->mono[index].faces);
		bank->mono[index].base=0;
	}
}

static lv_font_t*aux_lv_font_ensure_cjk(aux_lv_font_faces*faces){
	if(!faces->cjk_tried){
		faces->cjk_tried=true;
		faces->cjk=aux_lv_font_create(aux_lv_font_cjk_ttf,aux_lv_font_cjk_ttf_end,faces->size);
		if(faces->cjk){
			faces->cjk->fallback=faces->cjk_loader.fallback;
			faces->cjk_loader.fallback=faces->cjk;
		}
	}
	return faces->cjk;
}

static lv_font_t*aux_lv_font_ensure_cjk_extra(aux_lv_font_faces*faces){
	if(!faces->cjk_extra_tried){
		faces->cjk_extra_tried=true;
		faces->cjk_extra=aux_lv_cjk_extra_create(faces->cjk_extra_path,faces->size);
		if(faces->cjk_extra){
			faces->cjk_extra->fallback=faces->cjk_extra_loader.fallback;
			faces->cjk_extra_loader.fallback=faces->cjk_extra;
		}
	}
	return faces->cjk_extra;
}

static lv_font_t*aux_lv_font_ensure_icons(aux_lv_font_faces*faces){
	if(!faces->icons_tried){
		faces->icons_tried=true;
		faces->icons=aux_lv_font_create(aux_lv_font_icons_ttf,aux_lv_font_icons_ttf_end,faces->size);
		if(faces->icons){
			faces->icons->fallback=faces->icons_loader.fallback;
			faces->icons_loader.fallback=faces->icons;
		}
	}
	return faces->icons;
}

static bool aux_lv_font_lazy_cjk_dsc(
	const lv_font_t*font,lv_font_glyph_dsc_t*dsc_out,uint32_t letter,uint32_t letter_next
){
	aux_lv_font_faces*faces=font?font->user_data:NULL;
	(void)dsc_out;(void)letter_next;
	/* Private Use Area glyphs belong to the icon face, not CJK. */
	if(!faces||(letter>=0xe000U&&letter<=0xf8ffU))return false;
	(void)aux_lv_font_ensure_cjk(faces);
	return false;
}

static bool aux_lv_font_lazy_cjk_extra_dsc(
	const lv_font_t*font,lv_font_glyph_dsc_t*dsc_out,uint32_t letter,uint32_t letter_next
){
	aux_lv_font_faces*faces=font?font->user_data:NULL;
	(void)dsc_out;(void)letter_next;
	if(!faces||(letter>=0xe000U&&letter<=0xf8ffU))return false;
	(void)aux_lv_font_ensure_cjk_extra(faces);
	return false;
}

static bool aux_lv_font_lazy_icons_dsc(
	const lv_font_t*font,lv_font_glyph_dsc_t*dsc_out,uint32_t letter,uint32_t letter_next
){
	aux_lv_font_faces*faces=font?font->user_data:NULL;
	(void)dsc_out;(void)letter;(void)letter_next;
	if(!faces)return false;
	(void)aux_lv_font_ensure_icons(faces);
	return false;
}

/* One size of a face, falling back lazily to CJK, GB2312, and then icons. */
static int aux_lv_font_faces_create_from(
	aux_lv_font_faces*faces,const uint8_t*data,size_t length,uint32_t base
){
	/* The faces are vector outlines: size them for the process ui dpi. */
	uint32_t size=shell_prefs_px(base);
	lv_fs_path_ex_t path;
	memset(faces,0,sizeof(*faces));
	lv_fs_make_path_from_buffer(&path,LV_FS_MEMFS_LETTER,data,(uint32_t)length);
	faces->primary=lv_freetype_font_create(
		(const char*)&path,LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
		size,LV_FREETYPE_FONT_STYLE_NORMAL
	);
	if(!faces->primary){
		aux_lv_font_faces_delete(faces);
		errno=ENOMEM;
		return -1;
	}
	if(!aux_lv_ft_bitmap_cb)aux_lv_ft_bitmap_cb=faces->primary->get_glyph_bitmap;
	faces->size=size;
	strlcpy(faces->cjk_extra_path,aux_lv_cjk_extra_path,sizeof(faces->cjk_extra_path));
	faces->cjk_loader=(lv_font_t){
		.get_glyph_dsc=aux_lv_font_lazy_cjk_dsc,
		.line_height=faces->primary->line_height,
		.base_line=faces->primary->base_line,
		.fallback=&faces->cjk_extra_loader,
		.user_data=faces,
	};
	faces->cjk_extra_loader=(lv_font_t){
		.get_glyph_dsc=aux_lv_font_lazy_cjk_extra_dsc,
		.line_height=faces->primary->line_height,
		.base_line=faces->primary->base_line,
		.fallback=&faces->icons_loader,
		.user_data=faces,
	};
	faces->icons_loader=(lv_font_t){
		.get_glyph_dsc=aux_lv_font_lazy_icons_dsc,
		.line_height=faces->primary->line_height,
		.base_line=faces->primary->base_line,
		.fallback=NULL,
		.user_data=faces,
	};
	faces->primary->fallback=&faces->cjk_loader;
	return 0;
}

static int aux_lv_font_faces_create(aux_lv_font_faces*faces,uint32_t base){
	return aux_lv_font_faces_create_from(
		faces,aux_lv_font_liberation_sans_ttf,aux_lv_font_liberation_sans_ttf_size,base
	);
}

static int aux_lv_font_bank_create(aux_lv_font_bank*bank){
	if(!bank){errno=EINVAL;return -1;}
	memset(bank,0,sizeof(*bank));
	if(!aux_lv_font_liberation_sans_ttf_size){
		errno=EINVAL;
		return -1;
	}
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		if(aux_lv_font_faces_create(
			&bank->faces[index],aux_lv_font_sizes[index]
		)<0){
			aux_lv_font_bank_clear(bank);
			return -1;
		}
	return 0;
}

static lv_font_t*aux_lv_font_bank_sized(
	aux_lv_font_bank*bank,uint32_t base,bool mono
){
	aux_lv_font_sized*sized;
	aux_lv_font_sized*list=mono?bank->mono:bank->sized;
	unsigned max=mono?AUX_LV_FONT_MONO_MAX:AUX_LV_FONT_SIZED_MAX;
	for(unsigned index=0;index<max;index++){
		sized=&list[index];
		if(sized->base==base)return sized->faces.primary;
		if(sized->base)continue;
		if(mono){
			if(aux_lv_font_faces_create_from(
				&sized->faces,aux_gui_font_liberation_mono_ttf,
				aux_gui_font_liberation_mono_ttf_size,base
			)<0)break;
		}else if(aux_lv_font_faces_create(&sized->faces,base)<0)break;
		sized->base=base;
		return sized->faces.primary;
	}
	return bank->faces[1].primary;
}

static lv_font_t*aux_lv_font_faces_pick(aux_lv_font_faces*faces,unsigned face){
	switch(face){
	case 0:return faces->primary;
	case 1:return aux_lv_font_ensure_cjk(faces)?:faces->primary;
	case 2:return aux_lv_font_ensure_cjk_extra(faces)?:faces->primary;
	case 3:return aux_lv_font_ensure_icons(faces)?:faces->primary;
	default:return faces->primary;
	}
}

static lv_font_t*aux_lv_font_bank_face(
	aux_lv_font_bank*bank,uint32_t base,bool mono,unsigned face
){
	lv_font_t*primary;
	if(!mono){
		for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
			if(aux_lv_font_sizes[index]==base)
				return aux_lv_font_faces_pick(&bank->faces[index],face);
	}
	primary=aux_lv_font_bank_sized(bank,base,mono);
	for(unsigned index=0;index<(mono?AUX_LV_FONT_MONO_MAX:AUX_LV_FONT_SIZED_MAX);index++){
		aux_lv_font_sized*sized=mono?&bank->mono[index]:&bank->sized[index];
		if(sized->base==base)return aux_lv_font_faces_pick(&sized->faces,face);
	}
	return primary;
}

static const lv_font_t*aux_lv_font_rebind(
	const aux_lv_font_bank*old,aux_lv_font_bank*new,const lv_font_t*font
){
	if(!font)return NULL;
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++){
		const aux_lv_font_faces*faces=&old->faces[index];
		if(font==faces->primary)return aux_lv_font_bank_face(
			new,aux_lv_font_sizes[index],false,0
		);
		if(font==faces->cjk)return aux_lv_font_bank_face(
			new,aux_lv_font_sizes[index],false,1
		);
		if(font==faces->cjk_extra)return aux_lv_font_bank_face(
			new,aux_lv_font_sizes[index],false,2
		);
		if(font==faces->icons)return aux_lv_font_bank_face(
			new,aux_lv_font_sizes[index],false,3
		);
	}
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++){
		const aux_lv_font_sized*sized=&old->sized[index];
		if(!sized->base)continue;
		if(font==sized->faces.primary)return aux_lv_font_bank_face(
			new,sized->base,false,0
		);
		if(font==sized->faces.cjk)return aux_lv_font_bank_face(
			new,sized->base,false,1
		);
		if(font==sized->faces.cjk_extra)return aux_lv_font_bank_face(
			new,sized->base,false,2
		);
		if(font==sized->faces.icons)return aux_lv_font_bank_face(
			new,sized->base,false,3
		);
	}
	for(unsigned index=0;index<AUX_LV_FONT_MONO_MAX;index++){
		const aux_lv_font_sized*sized=&old->mono[index];
		if(!sized->base)continue;
		if(font==sized->faces.primary)return aux_lv_font_bank_face(
			new,sized->base,true,0
		);
		if(font==sized->faces.cjk)return aux_lv_font_bank_face(
			new,sized->base,true,1
		);
		if(font==sized->faces.cjk_extra)return aux_lv_font_bank_face(
			new,sized->base,true,2
		);
		if(font==sized->faces.icons)return aux_lv_font_bank_face(
			new,sized->base,true,3
		);
	}
	return font;
}

static void aux_lv_fonts_rebind_obj(
	lv_obj_t*obj,const aux_lv_font_bank*old,aux_lv_font_bank*new
){
	uint32_t count;
	if(!obj)return;
	for(uint32_t index=0;index<obj->style_cnt;index++){
		lv_obj_style_t*style=&obj->styles[index];
		lv_style_value_t value;
		const lv_font_t*font;
		if(style->is_trans||lv_style_get_prop(
			style->style,LV_STYLE_TEXT_FONT,&value
		)!=LV_STYLE_RES_FOUND)continue;
		font=aux_lv_font_rebind(old,new,value.ptr);
		if(font==value.ptr)continue;
		value.ptr=font;
		if(style->is_local)lv_obj_set_local_style_prop(
			obj,LV_STYLE_TEXT_FONT,value,style->selector
		);
		else{
			lv_style_set_prop(
				(lv_style_t*)style->style,LV_STYLE_TEXT_FONT,value
			);
			lv_obj_refresh_style(
				obj,lv_obj_style_get_selector_part(style->selector),
				LV_STYLE_TEXT_FONT
			);
		}
	}
	count=lv_obj_get_child_count(obj);
	for(uint32_t index=0;index<count;index++)aux_lv_fonts_rebind_obj(
		lv_obj_get_child(obj,(int32_t)index),old,new
	);
}

static void aux_lv_fonts_rebind_display(
	lv_display_t*display,const aux_lv_font_bank*old,aux_lv_font_bank*new
){
	lv_theme_t*theme;
	if(!display)return;
	for(uint32_t index=0;index<display->screen_cnt;index++)
		aux_lv_fonts_rebind_obj(display->screens[index],old,new);
	aux_lv_fonts_rebind_obj(display->scr_to_load,old,new);
	aux_lv_fonts_rebind_obj(display->bottom_layer,old,new);
	aux_lv_fonts_rebind_obj(display->prev_scr,old,new);
	aux_lv_fonts_rebind_obj(display->act_scr,old,new);
	aux_lv_fonts_rebind_obj(display->top_layer,old,new);
	aux_lv_fonts_rebind_obj(display->sys_layer,old,new);
	theme=lv_display_get_theme(display);
	if(theme){
		theme->font_small=aux_lv_font_rebind(old,new,theme->font_small);
		theme->font_normal=aux_lv_font_rebind(old,new,theme->font_normal);
		theme->font_large=aux_lv_font_rebind(old,new,theme->font_large);
	}
}

/* Who uses the sizes of the old bank uses those of the new one. */
static void aux_lv_fonts_carry(const aux_lv_font_bank*old,aux_lv_font_bank*new){
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++)
		if(old->sized[index].refs)(void)aux_lv_font_bank_sized(new,old->sized[index].base,false);
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++){
		aux_lv_font_sized*sized=&new->sized[index];
		for(unsigned from=0;sized->base&&from<AUX_LV_FONT_SIZED_MAX;from++)
			if(old->sized[from].base==sized->base){
				sized->refs+=old->sized[from].refs;
				sized->shared|=old->sized[from].shared;
			}
	}
}

int aux_lv_fonts_init(void){
	uint32_t dpi=shell_prefs_ui_dpi();
	aux_lv_font_bank*next;
	if(aux_lv_fonts_ready&&aux_lv_fonts_dpi==dpi)return 0;
	next=calloc(1,sizeof(*next));
	if(!next){
		errno=ENOMEM;
		return -1;
	}
	if(aux_lv_font_bank_create(next)<0){
		free(next);
		return -1;
	}
	if(aux_lv_fonts_ready){
		aux_lv_font_bank*old=aux_lv_font_bank_current;
		aux_lv_font_bank_current=next;
		aux_lv_fonts_dpi=dpi;
		aux_lv_fonts_ready=true;
		aux_m3_styles_rebuild_fonts();
		for(lv_display_t*display=lv_display_get_next(NULL);display;
			display=lv_display_get_next(display))
			aux_lv_fonts_rebind_display(
				display,old,aux_lv_font_bank_current
			);
		aux_lv_fonts_carry(old,aux_lv_font_bank_current);
		aux_lv_font_bank_clear(old);
		free(old);
		for(lv_display_t*display=lv_display_get_next(NULL);display;
			display=lv_display_get_next(display))
			aux_lv_fonts_apply_display(display);
		return 0;
	}
	aux_lv_font_bank_current=next;
	aux_lv_fonts_dpi=dpi;
	aux_lv_fonts_ready=true;
	for(lv_display_t*display=lv_display_get_next(NULL);display;
		display=lv_display_get_next(display))
		aux_lv_fonts_apply_display(display);
	return 0;
}

void aux_lv_fonts_deinit(void){
	if(!aux_lv_fonts_ready)return;
	aux_lv_font_bank_clear(aux_lv_font_bank_current);
	free(aux_lv_font_bank_current);
	aux_lv_font_bank_current=NULL;
	aux_lv_fonts_dpi=0;
	aux_lv_fonts_ready=false;
}

/* The slot of a size; a new one takes a free slot, or that of a size given back. */
static aux_lv_font_sized*aux_lv_font_sized_get(uint32_t base_px){
	aux_lv_font_sized*slot=NULL;
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++){
		aux_lv_font_sized*sized=&aux_lv_sized[index];
		if(sized->base==base_px)return sized;
		if(!sized->shared&&!sized->refs&&(!slot||(slot->base&&!sized->base)))slot=sized;
	}
	if(!slot){errno=ENOSPC;return NULL;}
	if(slot->base)aux_lv_font_faces_delete(&slot->faces);
	*slot=(aux_lv_font_sized){0};
	if(aux_lv_font_faces_create(&slot->faces,base_px)<0)return NULL;
	slot->base=base_px;
	return slot;
}

const lv_font_t*aux_lv_font_px(uint32_t base_px){
	if(!base_px||aux_lv_fonts_init()<0)return LV_FONT_DEFAULT;
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		if(aux_lv_font_sizes[index]==base_px)return aux_lv_faces[index].primary;
	aux_lv_font_sized*sized=aux_lv_font_sized_get(base_px);
	if(!sized)return aux_lv_font_normal();
	/* Nobody says when this one is no longer needed. */
	sized->shared=true;
	return sized->faces.primary;
}

const lv_font_t*aux_lv_font_px_get(uint32_t base_px){
	aux_lv_font_sized*sized;
	if(!base_px){errno=EINVAL;return NULL;}
	if(aux_lv_fonts_init()<0)return NULL;
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		if(aux_lv_font_sizes[index]==base_px)return aux_lv_faces[index].primary;
	if(!(sized=aux_lv_font_sized_get(base_px)))return NULL;
	sized->refs++;
	return sized->faces.primary;
}

void aux_lv_font_px_put(uint32_t base_px){
	if(!aux_lv_font_bank_current)return;
	for(unsigned index=0;base_px&&index<AUX_LV_FONT_SIZED_MAX;index++)
		if(aux_lv_sized[index].base==base_px&&aux_lv_sized[index].refs)aux_lv_sized[index].refs--;
}

unsigned aux_lv_font_serial(void){
	return aux_lv_font_freed;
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

uint32_t aux_lv_font_px_of(const lv_font_t*font){
	int32_t line;
	if(!font)return 0;
	if(aux_lv_font_bank_current){
		for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
			if(aux_lv_faces[index].primary==font)return aux_lv_font_sizes[index];
		for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++)
			if(aux_lv_sized[index].base&&aux_lv_sized[index].faces.primary==font)
				return aux_lv_sized[index].base;
		for(unsigned index=0;index<AUX_LV_FONT_MONO_MAX;index++)
			if(aux_lv_mono[index].base&&aux_lv_mono[index].faces.primary==font)
				return aux_lv_mono[index].base;
	}
	line=lv_font_get_line_height(font);
	return line>0?(uint32_t)line:0;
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
	for(index=0;index<obj->style_cnt;index++){
		lv_obj_style_t*style=&obj->styles[index];
		lv_style_value_t value;
		if(!style->is_local||style->is_trans||
			lv_style_get_prop(style->style,LV_STYLE_TEXT_FONT,&value)!=
			LV_STYLE_RES_FOUND||!aux_lv_font_is_stock(value.ptr))continue;
		lv_obj_set_local_style_prop(
			obj,LV_STYLE_TEXT_FONT,
			(lv_style_value_t){.ptr=aux_lv_font_normal()},style->selector
		);
	}
	font=lv_obj_get_style_text_font(obj,0);
	if(aux_lv_font_is_stock(font))lv_obj_set_style_text_font(obj,aux_lv_font_normal(),0);
	count=lv_obj_get_child_count(obj);
	for(index=0;index<count;index++)aux_lv_fonts_apply_obj(lv_obj_get_child(obj,index));
}

static void aux_lv_fonts_apply_display(lv_display_t*display){
	lv_theme_t*theme;
	const lv_font_t*font;
	if(!display)return;
	font=aux_lv_font_normal();
	theme=lv_display_get_theme(display);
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
	for(uint32_t index=0;index<display->screen_cnt;index++)
		aux_lv_fonts_apply_obj(display->screens[index]);
	aux_lv_fonts_apply_obj(display->scr_to_load);
	aux_lv_fonts_apply_obj(display->bottom_layer);
	aux_lv_fonts_apply_obj(display->prev_scr);
	aux_lv_fonts_apply_obj(display->act_scr);
	aux_lv_fonts_apply_obj(display->top_layer);
	aux_lv_fonts_apply_obj(display->sys_layer);
}

void aux_lv_fonts_apply(lv_display_t*display){
	if(!display)return;
	if(aux_lv_fonts_init()<0)return;
	aux_lv_fonts_apply_display(display);
}

const lv_font_t*aux_lv_font_small(void){
	return aux_lv_font_bank_current&&aux_lv_faces[0].primary?
		aux_lv_faces[0].primary:LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_normal(void){
	return aux_lv_font_bank_current&&aux_lv_faces[1].primary?
		aux_lv_faces[1].primary:LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_large(void){
	return aux_lv_font_bank_current&&aux_lv_faces[2].primary?
		aux_lv_faces[2].primary:LV_FONT_DEFAULT;
}

#else /* !LV_USE_FREETYPE */

int aux_lv_fonts_init(void){
	return 0;
}

void aux_lv_fonts_deinit(void){
}

void aux_lv_font_set_cjk_extra_path(const char*path){
	(void)path;
}

void aux_lv_fonts_apply(lv_display_t*display){
	(void)display;
}

const lv_font_t*aux_lv_font_px(uint32_t base_px){
	(void)base_px;
	return LV_FONT_DEFAULT;
}

const lv_font_t*aux_lv_font_px_get(uint32_t base_px){
	return aux_lv_font_px(base_px);
}

void aux_lv_font_px_put(uint32_t base_px){
	(void)base_px;
}

unsigned aux_lv_font_serial(void){
	return 0;
}

const lv_font_t*aux_lv_font_mono_px(uint32_t base_px){
	(void)base_px;
	return LV_FONT_DEFAULT;
}

uint32_t aux_lv_font_px_of(const lv_font_t*font){
	int32_t line=font?lv_font_get_line_height(font):0;
	return line>0?(uint32_t)line:0;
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

bool aux_lv_font_bitmap_immutable(const lv_font_t*font){
	return font&&font->get_glyph_bitmap==lv_font_get_bitmap_fmt_txt;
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
