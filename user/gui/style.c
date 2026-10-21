/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/style.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<string.h>

/*
 * The canvas drawing helpers provide the faces; an LVGL application links the
 * metrics alone, so the reference stays weak and the style simply has no font.
 */
extern void gui_style_attach_fonts(gui_style*style)__attribute__((weak));
extern void gui_font_set_dpi(uint32_t dpi)__attribute__((weak));

static uint16_t gui_style_clamp(uint32_t value,uint32_t low,uint32_t high){
	if(value<low)value=low;
	if(value>high)value=high;
	return (uint16_t)value;
}

void gui_style_init_theme(
	gui_style*style,const gui_theme*theme,uint32_t dpi,uint32_t width
){
	uint16_t unit;
	uint32_t text;
	if(!style)return;
	memset(style,0,sizeof(*style));
	if(theme)style->theme=*theme;
	else gui_theme_load(&style->theme);
	style->dpi=dpi?:SHELL_PREFS_DPI_DEFAULT;
	if(gui_style_attach_fonts){
		/* Text and the process's base sizes follow the density the style is scaled to. */
		if(gui_font_set_dpi)gui_font_set_dpi(style->dpi);
		shell_prefs_set_ui_dpi(style->dpi);
		gui_style_attach_fonts(style);
	}
	style->compact=width&&width<GUI_STYLE_COMPACT_WIDTH;
	/*
	 * Everything is a multiple of one density-scaled step, so a phone and a
	 * desktop keep the same proportions instead of the same pixel counts.
	 */
	text=style->ui?style->ui->glyph_height:shell_prefs_scale(15,style->dpi);
	unit=gui_style_clamp(shell_prefs_scale(4,style->dpi),3,10);
	style->unit=unit;
	style->gap=(uint16_t)(unit+unit/2U);
	style->pad=(uint16_t)(unit*2U);
	style->radius=(uint16_t)(unit+unit/2U);
	/* Touch needs a taller target than a pointer does. */
	style->control=(uint16_t)(style->compact?unit*11U:unit*8U);
	style->bar=(uint16_t)(style->compact?unit*14U:unit*10U);
	style->row=(uint16_t)(style->compact?unit*12U:unit*8U);
	style->status=(uint16_t)(unit*7U);
	style->header=(uint16_t)(unit*7U);
	if(style->control<text+unit*2U)
		style->control=(uint16_t)(text+unit*2U);
	if(style->row<text+unit*2U)
		style->row=(uint16_t)(text+unit*2U);
	if(style->status<text+unit)
		style->status=(uint16_t)(text+unit);
	if(style->header<text+unit)
		style->header=(uint16_t)(text+unit);
	if(style->bar<style->control+unit*2U)
		style->bar=(uint16_t)(style->control+unit*2U);
	style->theme.radius=style->radius;
	style->theme.padding=style->pad;
	style->theme.spacing=style->gap;
	style->theme.control_height=style->control;
}

static uint32_t gui_style_output_dpi;
static gui_style gui_style_shared;
static bool gui_style_shared_ready;
static uint32_t gui_style_shared_width;

void gui_style_set_output_dpi(uint32_t dpi){
	if(gui_style_output_dpi==dpi)return;
	gui_style_output_dpi=dpi;
	/* A style sized before the window opened follows the output it opened on. */
	if(gui_style_shared_ready)gui_style_init(&gui_style_shared,gui_style_shared_width);
}

void gui_style_init(gui_style*style,uint32_t width){
	shell_prefs prefs;
	gui_theme theme;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_theme_select(&theme,prefs.theme);
	gui_style_init_theme(style,&theme,shell_prefs_resolve_dpi(prefs.dpi,gui_style_output_dpi),width);
}

bool gui_style_sync(gui_style*style,uint32_t width){
	shell_prefs prefs;
	bool compact;
	if(!style)return false;
	shell_prefs_init(&prefs);
	if(shell_prefs_load(&prefs,NULL)<0)return false;
	compact=width&&width<GUI_STYLE_COMPACT_WIDTH;
	if(prefs.theme==style->theme.kind&&shell_prefs_resolve_dpi(prefs.dpi,gui_style_output_dpi)==style->dpi&&
		compact==style->compact)return false;
	gui_style_init(style,width);
	return true;
}

const gui_style*gui_style_current(void){
	if(!gui_style_shared_ready){
		gui_style_init(&gui_style_shared,0);
		gui_style_shared_ready=true;
	}
	return &gui_style_shared;
}

bool gui_style_update(uint32_t width){
	gui_style_shared_width=width;
	if(!gui_style_shared_ready){
		gui_style_init(&gui_style_shared,width);
		gui_style_shared_ready=true;
		return true;
	}
	return gui_style_sync(&gui_style_shared,width);
}

uint32_t gui_style_px(uint32_t base_px){
	return shell_prefs_scale(base_px,gui_style_current()->dpi);
}

gui_color gui_style_surface_color(
	const gui_style*style,gui_style_surface surface
){
	if(!style)return GUI_COLOR_BLACK;
	switch(surface){
	case GUI_STYLE_SURFACE_RAISED:return style->theme.surface_alt;
	case GUI_STYLE_SURFACE_SUNKEN:return style->theme.surface;
	case GUI_STYLE_SURFACE_WINDOW:
	default:return style->theme.background;
	}
}
