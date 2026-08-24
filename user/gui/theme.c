/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/theme.h>
#include<errno.h>

void gui_theme_default(gui_theme*theme){
	if(!theme)return;
	*theme=(gui_theme){
		.background=GUI_COLOR(24,27,32,255),
		.surface=GUI_COLOR(36,40,48,255),
		.surface_alt=GUI_COLOR(48,53,63,255),
		.foreground=GUI_COLOR(236,239,244,255),
		.muted=GUI_COLOR(157,165,180,255),
		.accent=GUI_COLOR(77,166,255,255),
		.accent_text=GUI_COLOR(255,255,255,255),
		.border=GUI_COLOR(86,94,108,255),
		.focus=GUI_COLOR(255,193,7,255),
		.border_width=1,
		.radius=3,
		.padding=8,
		.spacing=6,
		.control_height=28,
	};
}

int gui_theme_set_density(gui_theme*theme,gui_theme_density density){
	if(!theme||density>GUI_THEME_TOUCH){errno=EINVAL;return -1;}
	switch(density){
	case GUI_THEME_COMPACT:
		theme->padding=5,theme->spacing=4,theme->control_height=22,theme->radius=2;
		break;
	case GUI_THEME_DESKTOP:
		theme->padding=8,theme->spacing=6,theme->control_height=28,theme->radius=3;
		break;
	case GUI_THEME_TOUCH:
		theme->padding=12,theme->spacing=10,theme->control_height=44,theme->radius=4;
		break;
	}
	return 0;
}

void gui_theme_high_contrast(gui_theme*theme,bool enabled){
	if(!theme)return;
	if(enabled){
		theme->background=GUI_COLOR_BLACK;
		theme->surface=GUI_COLOR_BLACK;
		theme->surface_alt=GUI_COLOR(32,32,32,255);
		theme->foreground=GUI_COLOR_WHITE;
		theme->muted=GUI_COLOR(224,224,224,255);
		theme->accent=GUI_COLOR(0,224,255,255);
		theme->accent_text=GUI_COLOR_BLACK;
		theme->border=GUI_COLOR_WHITE;
		theme->focus=GUI_COLOR(255,255,0,255);
		theme->border_width=2;
		theme->radius=0;
	}else gui_theme_default(theme);
	theme->high_contrast=enabled;
}

gui_color gui_theme_blend(gui_color first,gui_color second,uint8_t amount){
	unsigned inverse=255-amount;
	return (gui_color){
		(uint8_t)(((unsigned)first.red*amount+(unsigned)second.red*inverse+127)/255),
		(uint8_t)(((unsigned)first.green*amount+(unsigned)second.green*inverse+127)/255),
		(uint8_t)(((unsigned)first.blue*amount+(unsigned)second.blue*inverse+127)/255),
		(uint8_t)(((unsigned)first.alpha*amount+(unsigned)second.alpha*inverse+127)/255),
	};
}

gui_color gui_theme_text_on(gui_color background){
	unsigned luminance=(unsigned)background.red*299U+
		(unsigned)background.green*587U+(unsigned)background.blue*114U;
	return luminance>=128000U?GUI_COLOR_BLACK:GUI_COLOR_WHITE;
}
