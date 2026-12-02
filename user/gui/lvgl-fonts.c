/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<fcntl.h>
#include<stdint.h>
#include<unistd.h>
#include<misc/lv_fs_private.h>
#include<themes/lv_theme_private.h>

#if LV_USE_FREETYPE

#define AUX_LV_FONT_FACE_COUNT 3U

typedef struct aux_lv_font_faces{
	lv_font_t*primary;
	lv_font_t*cjk;
	lv_font_t*cjk_extra;
	lv_font_t*icons;
}aux_lv_font_faces;

/*
 * All of GB2312, for text from outside such as Wi-Fi SSIDs. It is too big to
 * embed, so an image may install it; FreeType reads it through a read-only
 * LVGL file driver, so only the glyphs in use are read and a file truncated
 * later only fails those glyphs.
 */
#define AUX_LV_FONT_PATH_MAX 256U
#define AUX_LV_FONT_FS_LETTER 'F'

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
static lv_font_t*aux_lv_cjk_extra_create(uint32_t size){
	char path[AUX_LV_FONT_PATH_MAX+2U];
	if(!aux_lv_cjk_extra_path[0]||access(aux_lv_cjk_extra_path,R_OK))return NULL;
	if(snprintf(path,sizeof(path),"%c:%s",AUX_LV_FONT_FS_LETTER,aux_lv_cjk_extra_path)>=(int)sizeof(path))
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
	if(faces->cjk_extra)lv_freetype_font_delete(faces->cjk_extra);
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
	faces->cjk_extra=aux_lv_cjk_extra_create(size);
	/* A missing or broken extra face only costs the characters the subset lacks. */
	if(faces->cjk_extra){
		faces->cjk->fallback=faces->cjk_extra;
		faces->cjk_extra->fallback=faces->icons;
	}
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

uint32_t aux_lv_font_px_of(const lv_font_t*font){
	int32_t line;
	if(!font)return 0;
	for(unsigned index=0;index<AUX_LV_FONT_FACE_COUNT;index++)
		if(aux_lv_faces[index].primary==font)return aux_lv_font_sizes[index];
	for(unsigned index=0;index<AUX_LV_FONT_SIZED_MAX;index++)
		if(aux_lv_sized[index].base&&aux_lv_sized[index].faces.primary==font)
			return aux_lv_sized[index].base;
	for(unsigned index=0;index<AUX_LV_FONT_MONO_MAX;index++)
		if(aux_lv_mono[index].base&&aux_lv_mono[index].faces.primary==font)
			return aux_lv_mono[index].base;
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
