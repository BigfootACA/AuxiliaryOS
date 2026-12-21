/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-material-private.h"
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/theme.h>
#include<gui/theme-pack.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<math.h>
#include<string.h>
#include<themes/lv_theme_private.h>

/*
 * Tones are CIELAB lightness, which is what Material's HCT tone is; the hue
 * and chroma come from the seed's a* and b*, scaled per palette and given up
 * step by step where a tone cannot hold them inside sRGB.
 */
typedef struct aux_m3_lab{
	float l;
	float a;
	float b;
}aux_m3_lab;

/* The hue and chroma of one tonal palette. */
typedef struct aux_m3_palette{
	float a;
	float b;
}aux_m3_palette;

#define AUX_M3_ERROR_SEED lv_color_make(0xb3,0x26,0x1e)
/* Material's 12% state layer, as LVGL opacity. */
#define AUX_M3_STATE_OPA 31
#define AUX_M3_DISABLED_TEXT_OPA 97

static lv_theme_t aux_m3_theme;
static aux_m3_scheme aux_m3_current;
static aux_m3_styles aux_m3_style;
static lv_color_filter_dsc_t aux_m3_press_filter;
static bool aux_m3_styles_ready;

static float aux_m3_linear(uint8_t channel){
	float value=(float)channel/255.0f;
	return value<=0.04045f?value/12.92f:powf((value+0.055f)/1.055f,2.4f);
}

static uint8_t aux_m3_encode(float value){
	if(value<=0.0f)return 0;
	if(value>=1.0f)return 255;
	value=value<=0.0031308f?12.92f*value:1.055f*powf(value,1.0f/2.4f)-0.055f;
	return (uint8_t)(value*255.0f+0.5f);
}

static float aux_m3_lab_f(float value){
	return value>0.008856f?powf(value,1.0f/3.0f):7.787f*value+16.0f/116.0f;
}

static float aux_m3_lab_f_inverse(float value){
	float cube=value*value*value;
	return cube>0.008856f?cube:(value-16.0f/116.0f)/7.787f;
}

static aux_m3_lab aux_m3_to_lab(lv_color_t color){
	float red=aux_m3_linear(color.red);
	float green=aux_m3_linear(color.green);
	float blue=aux_m3_linear(color.blue);
	float x=aux_m3_lab_f((0.4124f*red+0.3576f*green+0.1805f*blue)/0.95047f);
	float y=aux_m3_lab_f(0.2126f*red+0.7152f*green+0.0722f*blue);
	float z=aux_m3_lab_f((0.0193f*red+0.1192f*green+0.9505f*blue)/1.08883f);
	return (aux_m3_lab){116.0f*y-16.0f,500.0f*(x-y),200.0f*(y-z)};
}

/* Linear sRGB of a CIELAB colour; false when it falls outside the gamut. */
static bool aux_m3_from_lab(aux_m3_lab lab,float rgb[3]){
	float fy=(lab.l+16.0f)/116.0f;
	float x=0.95047f*aux_m3_lab_f_inverse(fy+lab.a/500.0f);
	float y=aux_m3_lab_f_inverse(fy);
	float z=1.08883f*aux_m3_lab_f_inverse(fy-lab.b/200.0f);
	rgb[0]=3.2406f*x-1.5372f*y-0.4986f*z;
	rgb[1]=-0.9689f*x+1.8758f*y+0.0415f*z;
	rgb[2]=0.0557f*x-0.2040f*y+1.0570f*z;
	for(unsigned index=0;index<3U;index++)
		if(rgb[index]<-0.001f||rgb[index]>1.001f)return false;
	return true;
}

static aux_m3_palette aux_m3_palette_from(lv_color_t seed,uint8_t chroma_percent,float turn_degrees){
	aux_m3_lab lab=aux_m3_to_lab(seed);
	float scale=(float)chroma_percent/100.0f;
	float angle=turn_degrees*3.14159265f/180.0f;
	float cosine=cosf(angle),sine=sinf(angle);
	return (aux_m3_palette){
		(lab.a*cosine-lab.b*sine)*scale,
		(lab.a*sine+lab.b*cosine)*scale,
	};
}

static lv_color_t aux_m3_palette_tone(const aux_m3_palette*palette,uint8_t tone){
	aux_m3_lab lab={(float)(tone>100U?100U:tone),palette->a,palette->b};
	float rgb[3];
	/* Keep the tone and hue; give up chroma until the colour fits in sRGB. */
	for(unsigned step=0;step<32U&&!aux_m3_from_lab(lab,rgb);step++)
		lab.a*=0.9f,lab.b*=0.9f;
	return lv_color_make(aux_m3_encode(rgb[0]),aux_m3_encode(rgb[1]),aux_m3_encode(rgb[2]));
}

lv_color_t aux_m3_tone(lv_color_t seed,uint8_t tone,uint8_t chroma_percent){
	aux_m3_palette palette=aux_m3_palette_from(seed,chroma_percent,0.0f);
	return aux_m3_palette_tone(&palette,tone);
}

void aux_m3_scheme_from(aux_m3_scheme*scheme,shell_prefs_theme kind,lv_color_t seed){
	aux_m3_palette p,s,t,e,n,nv;
	if(!scheme)return;
	p=aux_m3_palette_from(seed,100,0.0f);
	s=aux_m3_palette_from(seed,33,0.0f);
	t=aux_m3_palette_from(seed,50,60.0f);
	e=aux_m3_palette_from(AUX_M3_ERROR_SEED,100,0.0f);
	n=aux_m3_palette_from(seed,8,0.0f);
	nv=aux_m3_palette_from(seed,16,0.0f);
	if(kind==SHELL_PREFS_THEME_LIGHT){
		*scheme=(aux_m3_scheme){
			.primary=aux_m3_palette_tone(&p,40),
			.on_primary=aux_m3_palette_tone(&p,100),
			.primary_container=aux_m3_palette_tone(&p,90),
			.on_primary_container=aux_m3_palette_tone(&p,10),
			.secondary=aux_m3_palette_tone(&s,40),
			.secondary_container=aux_m3_palette_tone(&s,90),
			.on_secondary_container=aux_m3_palette_tone(&s,10),
			.tertiary_container=aux_m3_palette_tone(&t,90),
			.on_tertiary_container=aux_m3_palette_tone(&t,10),
			.error=aux_m3_palette_tone(&e,40),
			.on_error=aux_m3_palette_tone(&e,100),
			.error_container=aux_m3_palette_tone(&e,90),
			.on_error_container=aux_m3_palette_tone(&e,10),
			.surface=aux_m3_palette_tone(&n,98),
			.on_surface=aux_m3_palette_tone(&n,10),
			.on_surface_variant=aux_m3_palette_tone(&nv,30),
			.surface_container_lowest=aux_m3_palette_tone(&n,100),
			.surface_container_low=aux_m3_palette_tone(&n,96),
			.surface_container=aux_m3_palette_tone(&n,94),
			.surface_container_high=aux_m3_palette_tone(&n,92),
			.surface_container_highest=aux_m3_palette_tone(&n,90),
			.inverse_surface=aux_m3_palette_tone(&n,20),
			.inverse_on_surface=aux_m3_palette_tone(&n,95),
			.outline=aux_m3_palette_tone(&nv,50),
			.outline_variant=aux_m3_palette_tone(&nv,80),
			.scrim=lv_color_black(),
			.dark=false,
		};
	}else if(kind==SHELL_PREFS_THEME_HIGH_CONTRAST){
		/* Black surfaces, white text and outlines strong enough to read alone. */
		*scheme=(aux_m3_scheme){
			.primary=aux_m3_palette_tone(&p,90),
			.on_primary=lv_color_black(),
			.primary_container=aux_m3_palette_tone(&p,80),
			.on_primary_container=lv_color_black(),
			.secondary=aux_m3_palette_tone(&s,90),
			.secondary_container=aux_m3_palette_tone(&s,85),
			.on_secondary_container=lv_color_black(),
			.tertiary_container=aux_m3_palette_tone(&t,85),
			.on_tertiary_container=lv_color_black(),
			.error=aux_m3_palette_tone(&e,85),
			.on_error=lv_color_black(),
			.error_container=aux_m3_palette_tone(&e,80),
			.on_error_container=lv_color_black(),
			.surface=lv_color_black(),
			.on_surface=lv_color_white(),
			.on_surface_variant=aux_m3_palette_tone(&nv,95),
			.surface_container_lowest=lv_color_black(),
			.surface_container_low=aux_m3_palette_tone(&n,4),
			.surface_container=aux_m3_palette_tone(&n,6),
			.surface_container_high=aux_m3_palette_tone(&n,8),
			.surface_container_highest=aux_m3_palette_tone(&n,12),
			.inverse_surface=lv_color_white(),
			.inverse_on_surface=lv_color_black(),
			.outline=aux_m3_palette_tone(&nv,90),
			.outline_variant=aux_m3_palette_tone(&nv,80),
			.scrim=lv_color_black(),
			.dark=true,
		};
	}else{
		*scheme=(aux_m3_scheme){
			.primary=aux_m3_palette_tone(&p,80),
			.on_primary=aux_m3_palette_tone(&p,20),
			.primary_container=aux_m3_palette_tone(&p,30),
			.on_primary_container=aux_m3_palette_tone(&p,90),
			.secondary=aux_m3_palette_tone(&s,80),
			.secondary_container=aux_m3_palette_tone(&s,30),
			.on_secondary_container=aux_m3_palette_tone(&s,90),
			.tertiary_container=aux_m3_palette_tone(&t,30),
			.on_tertiary_container=aux_m3_palette_tone(&t,90),
			.error=aux_m3_palette_tone(&e,80),
			.on_error=aux_m3_palette_tone(&e,20),
			.error_container=aux_m3_palette_tone(&e,30),
			.on_error_container=aux_m3_palette_tone(&e,90),
			.surface=aux_m3_palette_tone(&n,6),
			.on_surface=aux_m3_palette_tone(&n,90),
			.on_surface_variant=aux_m3_palette_tone(&nv,80),
			.surface_container_lowest=aux_m3_palette_tone(&n,4),
			.surface_container_low=aux_m3_palette_tone(&n,10),
			.surface_container=aux_m3_palette_tone(&n,12),
			.surface_container_high=aux_m3_palette_tone(&n,17),
			.surface_container_highest=aux_m3_palette_tone(&n,22),
			.inverse_surface=aux_m3_palette_tone(&n,90),
			.inverse_on_surface=aux_m3_palette_tone(&n,20),
			.outline=aux_m3_palette_tone(&nv,60),
			.outline_variant=aux_m3_palette_tone(&nv,30),
			.scrim=lv_color_black(),
			.dark=true,
		};
	}
}

void aux_m3_scheme_for(aux_m3_scheme*scheme,shell_prefs_theme kind){
	gui_theme source;
	gui_theme_select(&source,kind);
	aux_m3_scheme_from(
		scheme,kind,lv_color_make(source.accent.red,source.accent.green,source.accent.blue)
	);
}

int32_t aux_m3_dp(int32_t dp){
	if(dp<0)return -(int32_t)shell_prefs_px((uint32_t)-dp);
	return (int32_t)shell_prefs_px((uint32_t)dp);
}

const aux_m3_scheme*aux_m3_scheme_current(void){
	return &aux_m3_current;
}

const aux_m3_styles*aux_m3_styles_get(void){
	return &aux_m3_style;
}

/* The pressed state layer: on-colour over whatever the part draws. */
static lv_color_t aux_m3_press_filter_cb(const lv_color_filter_dsc_t*filter,lv_color_t color,lv_opa_t opa){
	(void)filter;
	return lv_color_mix(aux_m3_current.dark?lv_color_white():lv_color_black(),color,opa);
}

static void aux_m3_style_round(lv_style_t*style,int32_t radius,lv_color_t background,lv_color_t text){
	lv_style_set_radius(style,radius);
	lv_style_set_bg_color(style,background);
	lv_style_set_bg_opa(style,LV_OPA_COVER);
	lv_style_set_text_color(style,text);
	lv_style_set_border_width(style,0);
	lv_style_set_shadow_width(style,0);
}

static void aux_m3_style_elevated_edge(lv_style_t *style, lv_color_t border)
{
	/* Use tonal surface elevation + crisp edge instead of multi-pass blur shadows. */
	lv_style_set_shadow_width(style, 0);
	lv_style_set_border_width(style, aux_m3_dp(1));
	lv_style_set_border_color(style, border);
}

static void aux_m3_styles_buttons(aux_m3_styles*s,const aux_m3_scheme*c){
	aux_m3_style_round(&s->button,LV_RADIUS_CIRCLE,c->primary,c->on_primary);
	lv_style_set_min_height(&s->button,aux_m3_dp(40));
	lv_style_set_pad_hor(&s->button,aux_m3_dp(24));
	lv_style_set_pad_ver(&s->button,aux_m3_dp(10));
	lv_style_set_pad_column(&s->button,aux_m3_dp(8));
	lv_style_set_text_font(&s->button,aux_lv_font_px(14));
	lv_style_set_outline_width(&s->button,0);

	lv_style_set_bg_color(&s->button_checked,c->primary);
	lv_style_set_bg_opa(&s->button_checked,LV_OPA_COVER);
	lv_style_set_text_color(&s->button_checked,c->on_primary);

	lv_style_set_bg_color(&s->button_disabled,c->on_surface);
	lv_style_set_bg_opa(&s->button_disabled,AUX_M3_STATE_OPA);
	lv_style_set_text_color(&s->button_disabled,c->on_surface);
	lv_style_set_text_opa(&s->button_disabled,AUX_M3_DISABLED_TEXT_OPA);
	lv_style_set_border_color(&s->button_disabled,c->on_surface);
	lv_style_set_border_opa(&s->button_disabled,AUX_M3_STATE_OPA);
	lv_style_set_shadow_width(&s->button_disabled,0);
	lv_style_set_color_filter_opa(&s->button_disabled,LV_OPA_TRANSP);
	/* Kinds with no fill keep none when disabled; only the content dims. */
	lv_style_set_bg_opa(&s->button_disabled_clear,LV_OPA_TRANSP);

	lv_style_set_bg_color(&s->button_tonal,c->secondary_container);
	lv_style_set_text_color(&s->button_tonal,c->on_secondary_container);

	lv_style_set_bg_opa(&s->button_outlined,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->button_outlined,aux_m3_dp(1));
	lv_style_set_border_color(&s->button_outlined,c->outline);
	lv_style_set_text_color(&s->button_outlined,c->primary);

	lv_style_set_bg_opa(&s->button_text,LV_OPA_TRANSP);
	lv_style_set_pad_hor(&s->button_text,aux_m3_dp(12));
	lv_style_set_text_color(&s->button_text,c->primary);

	lv_style_set_bg_color(&s->button_elevated, c->surface_container_high);
	lv_style_set_text_color(&s->button_elevated, c->primary);
	lv_style_set_border_width(&s->button_elevated, 0);
	lv_style_set_shadow_width(&s->button_elevated, 0);

	lv_style_set_bg_opa(&s->button_icon,LV_OPA_TRANSP);
	lv_style_set_text_color(&s->button_icon,c->on_surface_variant);
	lv_style_set_width(&s->button_icon,aux_m3_dp(40));
	lv_style_set_height(&s->button_icon,aux_m3_dp(40));
	lv_style_set_pad_all(&s->button_icon,0);
	lv_style_set_text_font(&s->button_icon,aux_lv_font_px(20));

	lv_style_set_bg_color(&s->button_error,c->error);
	lv_style_set_text_color(&s->button_error,c->on_error);
}

static void aux_m3_styles_controls(aux_m3_styles*s,const aux_m3_scheme*c){
	aux_m3_style_round(&s->switch_main,LV_RADIUS_CIRCLE,c->surface_container_highest,c->on_surface);
	lv_style_set_width(&s->switch_main,aux_m3_dp(52));
	lv_style_set_height(&s->switch_main,aux_m3_dp(32));
	lv_style_set_border_width(&s->switch_main,aux_m3_dp(2));
	lv_style_set_border_color(&s->switch_main,c->outline);
	lv_style_set_pad_all(&s->switch_main,0);
	lv_style_set_bg_color(&s->switch_main_checked,c->primary);
	lv_style_set_border_color(&s->switch_main_checked,c->primary);
	lv_style_set_bg_opa(&s->switch_indicator,LV_OPA_TRANSP);
	aux_m3_style_round(&s->switch_knob,LV_RADIUS_CIRCLE,c->outline,c->on_surface);
	lv_style_set_pad_all(&s->switch_knob,-aux_m3_dp(8));
	lv_style_set_bg_color(&s->switch_knob_checked,c->on_primary);
	lv_style_set_pad_all(&s->switch_knob_checked,-aux_m3_dp(4));

	aux_m3_style_round(&s->track,LV_RADIUS_CIRCLE,c->secondary_container,c->on_surface);
	lv_style_set_bg_color(&s->track_indicator,c->primary);
	lv_style_set_bg_opa(&s->track_indicator,LV_OPA_COVER);
	lv_style_set_radius(&s->track_indicator,LV_RADIUS_CIRCLE);
	aux_m3_style_round(&s->slider_knob,LV_RADIUS_CIRCLE,c->primary,c->on_primary);
	lv_style_set_pad_all(&s->slider_knob,aux_m3_dp(6));

	lv_style_set_text_color(&s->checkbox,c->on_surface);
	lv_style_set_pad_column(&s->checkbox,aux_m3_dp(12));
	lv_style_set_bg_opa(&s->checkbox_box,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->checkbox_box,aux_m3_dp(2));
	lv_style_set_border_color(&s->checkbox_box,c->on_surface_variant);
	lv_style_set_radius(&s->checkbox_box,aux_m3_dp(2));
	lv_style_set_bg_color(&s->checkbox_box_checked,c->primary);
	lv_style_set_bg_opa(&s->checkbox_box_checked,LV_OPA_COVER);
	lv_style_set_border_color(&s->checkbox_box_checked,c->primary);
	lv_style_set_text_color(&s->checkbox_box_checked,c->on_primary);

	lv_style_set_bg_opa(&s->field,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->field,aux_m3_dp(1));
	lv_style_set_border_color(&s->field,c->outline);
	lv_style_set_radius(&s->field,aux_m3_dp(4));
	lv_style_set_pad_hor(&s->field,aux_m3_dp(16));
	lv_style_set_pad_ver(&s->field,aux_m3_dp(12));
	lv_style_set_text_color(&s->field,c->on_surface);
	lv_style_set_shadow_width(&s->field,0);
	lv_style_set_outline_width(&s->field,0);
	lv_style_set_border_color(&s->field_focused, c->primary);
	lv_style_set_outline_width(&s->field_focused, aux_m3_dp(2));
	lv_style_set_outline_pad(&s->field_focused, -aux_m3_dp(2));
	lv_style_set_outline_color(&s->field_focused, c->primary);
	lv_style_set_outline_opa(&s->field_focused, LV_OPA_COVER);
	lv_style_set_text_color(&s->field_placeholder,c->on_surface_variant);
	lv_style_set_border_color(&s->field_cursor, c->primary);
	lv_style_set_anim_duration(&s->field_cursor, 500);
	lv_style_set_bg_color(&s->text_selected,c->primary_container);
	lv_style_set_text_color(&s->text_selected,c->on_primary_container);

	aux_m3_style_round(&s->menu_surface, aux_m3_dp(4),
			   c->surface_container_high, c->on_surface);
	aux_m3_style_elevated_edge(&s->menu_surface, c->outline_variant);
	lv_style_set_bg_color(&s->menu_selected,c->secondary_container);
	lv_style_set_bg_opa(&s->menu_selected,LV_OPA_COVER);
	lv_style_set_text_color(&s->menu_selected,c->on_secondary_container);
}

static void aux_m3_styles_containers(aux_m3_styles*s,const aux_m3_scheme*c){
	aux_m3_style_round(&s->card_filled,aux_m3_dp(12),c->surface_container_highest,c->on_surface);
	lv_style_set_pad_all(&s->card_filled,aux_m3_dp(16));
	aux_m3_style_round(&s->card_outlined,aux_m3_dp(12),c->surface,c->on_surface);
	lv_style_set_pad_all(&s->card_outlined,aux_m3_dp(16));
	lv_style_set_border_width(&s->card_outlined,aux_m3_dp(1));
	lv_style_set_border_color(&s->card_outlined,c->outline_variant);
	aux_m3_style_round(&s->card_elevated, aux_m3_dp(12),
			   c->surface_container_high, c->on_surface);
	lv_style_set_pad_all(&s->card_elevated, aux_m3_dp(16));
	aux_m3_style_elevated_edge(&s->card_elevated, c->outline_variant);

	aux_m3_style_round(&s->tab_bar,0,c->surface,c->on_surface);
	lv_style_set_border_side(&s->tab_bar,LV_BORDER_SIDE_BOTTOM);
	lv_style_set_border_width(&s->tab_bar,aux_m3_dp(1));
	lv_style_set_border_color(&s->tab_bar,c->outline_variant);
	lv_style_set_pad_all(&s->tab_bar,0);
	lv_style_set_bg_opa(&s->tab_button,LV_OPA_TRANSP);
	lv_style_set_radius(&s->tab_button,0);
	lv_style_set_border_width(&s->tab_button,0);
	lv_style_set_shadow_width(&s->tab_button,0);
	lv_style_set_text_color(&s->tab_button,c->on_surface_variant);
	lv_style_set_text_font(&s->tab_button,aux_lv_font_px(14));
	lv_style_set_bg_opa(&s->tab_button_checked,LV_OPA_TRANSP);
	lv_style_set_text_color(&s->tab_button_checked,c->primary);
	lv_style_set_border_side(&s->tab_button_checked,LV_BORDER_SIDE_BOTTOM);
	lv_style_set_border_width(&s->tab_button_checked,aux_m3_dp(3));
	lv_style_set_border_color(&s->tab_button_checked,c->primary);

	aux_m3_style_round(&s->list,0,c->surface,c->on_surface);
	lv_style_set_pad_all(&s->list,0);
	lv_style_set_pad_row(&s->list,0);
	lv_style_set_bg_opa(&s->list_button,LV_OPA_TRANSP);
	lv_style_set_radius(&s->list_button,0);
	lv_style_set_border_width(&s->list_button,0);
	lv_style_set_pad_hor(&s->list_button,aux_m3_dp(16));
	lv_style_set_pad_ver(&s->list_button,aux_m3_dp(12));
	lv_style_set_pad_column(&s->list_button,aux_m3_dp(16));
	lv_style_set_text_color(&s->list_button,c->on_surface);
	lv_style_set_bg_opa(&s->list_text,LV_OPA_TRANSP);
	lv_style_set_text_color(&s->list_text,c->primary);
	lv_style_set_text_font(&s->list_text,aux_lv_font_px(14));
	lv_style_set_pad_hor(&s->list_text,aux_m3_dp(16));
	lv_style_set_pad_ver(&s->list_text,aux_m3_dp(8));

	aux_m3_style_round(&s->dialog, aux_m3_dp(28), c->surface_container_high, c->on_surface);
	lv_style_set_pad_all(&s->dialog, aux_m3_dp(24));
	lv_style_set_pad_row(&s->dialog, aux_m3_dp(16));
	aux_m3_style_elevated_edge(&s->dialog, c->outline);
	lv_style_set_text_color(&s->dialog_content,c->on_surface_variant);
	lv_style_set_bg_color(&s->scrim,c->scrim);
	lv_style_set_bg_opa(&s->scrim,LV_OPA_40);

	lv_style_set_bg_opa(&s->chart,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->chart,0);
	lv_style_set_line_color(&s->chart,c->outline_variant);
	lv_style_set_line_width(&s->chart,aux_m3_dp(1));
	lv_style_set_pad_all(&s->chart,aux_m3_dp(4));
	lv_style_set_bg_opa(&s->table,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->table,0);
	lv_style_set_pad_all(&s->table,0);
	lv_style_set_bg_opa(&s->table_cell,LV_OPA_TRANSP);
	lv_style_set_border_side(&s->table_cell,LV_BORDER_SIDE_BOTTOM);
	lv_style_set_border_width(&s->table_cell,aux_m3_dp(1));
	lv_style_set_border_color(&s->table_cell,c->outline_variant);
	lv_style_set_pad_hor(&s->table_cell,aux_m3_dp(16));
	lv_style_set_pad_ver(&s->table_cell,aux_m3_dp(10));
	lv_style_set_text_color(&s->table_cell,c->on_surface);

	aux_m3_style_round(&s->keyboard,0,c->surface_container,c->on_surface);
	lv_style_set_pad_all(&s->keyboard,aux_m3_dp(6));
	lv_style_set_pad_gap(&s->keyboard,aux_m3_dp(6));
	lv_style_set_pad_gap(&s->matrix,aux_m3_dp(8));
	aux_m3_style_round(&s->key,aux_m3_dp(8),c->surface_container_highest,c->on_surface);
	lv_style_set_bg_color(&s->key_checked,c->secondary_container);
	lv_style_set_text_color(&s->key_checked,c->on_secondary_container);
	lv_style_set_arc_color(&s->arc,c->secondary_container);
	lv_style_set_arc_width(&s->arc,aux_m3_dp(4));
	lv_style_set_arc_rounded(&s->arc,true);
	lv_style_set_bg_opa(&s->arc,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->arc,0);
	lv_style_set_arc_color(&s->arc_indicator,c->primary);
	lv_style_set_arc_width(&s->arc_indicator,aux_m3_dp(4));
	lv_style_set_arc_rounded(&s->arc_indicator,true);
	aux_m3_style_round(&s->roller,aux_m3_dp(12),c->surface_container,c->on_surface_variant);
}

static void aux_m3_styles_components(aux_m3_styles*s,const aux_m3_scheme*c){
	lv_style_set_bg_color(&s->app_bar,c->surface);
	lv_style_set_bg_opa(&s->app_bar,LV_OPA_COVER);
	lv_style_set_pad_hor(&s->app_bar,aux_m3_dp(8));
	lv_style_set_pad_column(&s->app_bar,aux_m3_dp(4));

	aux_m3_style_round(&s->group,aux_m3_dp(16),c->surface_container,c->on_surface);
	lv_style_set_pad_all(&s->group,aux_m3_dp(4));
	lv_style_set_pad_row(&s->group,0);

	lv_style_set_radius(&s->item,aux_m3_dp(12));
	lv_style_set_pad_hor(&s->item,aux_m3_dp(16));
	lv_style_set_pad_ver(&s->item,aux_m3_dp(8));
	lv_style_set_pad_column(&s->item,aux_m3_dp(16));
	lv_style_set_bg_color(&s->item_selected,c->secondary_container);
	lv_style_set_bg_opa(&s->item_selected,LV_OPA_COVER);
	lv_style_set_text_color(&s->item_selected,c->on_secondary_container);

	lv_style_set_text_color(&s->section,c->primary);
	lv_style_set_text_font(&s->section,aux_lv_font_px(14));
	lv_style_set_pad_left(&s->section,aux_m3_dp(16));
	lv_style_set_pad_top(&s->section,aux_m3_dp(16));
	lv_style_set_pad_bottom(&s->section,aux_m3_dp(8));

	lv_style_set_bg_color(&s->divider,c->outline_variant);
	lv_style_set_bg_opa(&s->divider,LV_OPA_COVER);
	lv_style_set_height(&s->divider,aux_m3_dp(1));

	lv_style_set_bg_opa(&s->chip,LV_OPA_TRANSP);
	lv_style_set_radius(&s->chip,aux_m3_dp(8));
	lv_style_set_border_width(&s->chip,aux_m3_dp(1));
	lv_style_set_border_color(&s->chip,c->outline);
	lv_style_set_text_color(&s->chip,c->on_surface_variant);
	lv_style_set_min_height(&s->chip,aux_m3_dp(32));
	lv_style_set_pad_hor(&s->chip,aux_m3_dp(16));
	lv_style_set_pad_ver(&s->chip,aux_m3_dp(6));
	lv_style_set_bg_color(&s->chip_checked,c->secondary_container);
	lv_style_set_bg_opa(&s->chip_checked,LV_OPA_COVER);
	lv_style_set_border_width(&s->chip_checked,0);
	lv_style_set_text_color(&s->chip_checked,c->on_secondary_container);

	lv_style_set_bg_color(&s->drawer,c->surface_container_low);
	lv_style_set_bg_opa(&s->drawer,LV_OPA_COVER);
	lv_style_set_pad_all(&s->drawer,aux_m3_dp(12));
	lv_style_set_pad_row(&s->drawer,0);
	lv_style_set_radius(&s->drawer_item,LV_RADIUS_CIRCLE);
	lv_style_set_height(&s->drawer_item,aux_m3_dp(56));
	lv_style_set_pad_hor(&s->drawer_item,aux_m3_dp(16));
	lv_style_set_pad_column(&s->drawer_item,aux_m3_dp(12));
	lv_style_set_text_color(&s->drawer_item,c->on_surface_variant);
	lv_style_set_bg_color(&s->drawer_item_selected,c->secondary_container);
	lv_style_set_bg_opa(&s->drawer_item_selected,LV_OPA_COVER);
	lv_style_set_text_color(&s->drawer_item_selected,c->on_secondary_container);

	lv_style_set_text_color(&s->text_variant,c->on_surface_variant);
}

static void aux_m3_styles_build(const aux_m3_scheme*c){
	aux_m3_styles*s=&aux_m3_style;
	lv_style_t*all=(lv_style_t*)s;
	for(size_t index=0;index<sizeof(*s)/sizeof(lv_style_t);index++){
		if(aux_m3_styles_ready)lv_style_reset(&all[index]);
		else lv_style_init(&all[index]);
	}
	aux_m3_styles_ready=true;

	lv_style_set_bg_color(&s->screen,c->surface);
	lv_style_set_bg_opa(&s->screen,LV_OPA_COVER);
	lv_style_set_text_color(&s->screen,c->on_surface);
	lv_style_set_text_font(&s->screen,aux_lv_font_normal());

	/* A layout box draws nothing, so only components look like surfaces. */
	lv_style_set_bg_opa(&s->plain,LV_OPA_TRANSP);
	lv_style_set_border_width(&s->plain,0);
	lv_style_set_shadow_width(&s->plain,0);
	lv_style_set_outline_width(&s->plain,0);
	lv_style_set_radius(&s->plain,0);
	lv_style_set_pad_all(&s->plain,0);
	lv_style_set_pad_gap(&s->plain,0);

	lv_style_set_bg_color(&s->scrollbar,c->on_surface_variant);
	lv_style_set_bg_opa(&s->scrollbar,LV_OPA_40);
	lv_style_set_radius(&s->scrollbar,LV_RADIUS_CIRCLE);
	lv_style_set_width(&s->scrollbar,aux_m3_dp(4));
	lv_style_set_pad_right(&s->scrollbar,aux_m3_dp(4));
	lv_style_set_pad_top(&s->scrollbar,aux_m3_dp(4));
	lv_style_set_pad_bottom(&s->scrollbar,aux_m3_dp(4));

	lv_color_filter_dsc_init(&aux_m3_press_filter,aux_m3_press_filter_cb);
	lv_style_set_color_filter_dsc(&s->pressed,&aux_m3_press_filter);
	lv_style_set_color_filter_opa(&s->pressed,AUX_M3_STATE_OPA+10);
	lv_style_set_bg_color(&s->state_layer,c->on_surface);
	lv_style_set_bg_opa(&s->state_layer,AUX_M3_STATE_OPA);
	lv_style_set_bg_color(&s->state_layer_primary,c->primary);
	lv_style_set_bg_opa(&s->state_layer_primary,AUX_M3_STATE_OPA);
	lv_style_set_outline_width(&s->focus_ring,aux_m3_dp(3));
	lv_style_set_outline_color(&s->focus_ring,c->secondary);
	lv_style_set_outline_pad(&s->focus_ring,aux_m3_dp(2));
	lv_style_set_outline_opa(&s->focus_ring,LV_OPA_COVER);
	/*
	 * Full-width rows: the parent clips an outside ring and the next row
	 * paints over it, so draw the same ring inside the row.
	 */
	lv_style_set_outline_width(&s->focus_ring_inset,aux_m3_dp(3));
	lv_style_set_outline_color(&s->focus_ring_inset,c->secondary);
	lv_style_set_outline_pad(&s->focus_ring_inset,-aux_m3_dp(3));
	lv_style_set_outline_opa(&s->focus_ring_inset,LV_OPA_COVER);

	aux_m3_styles_buttons(s,c);
	aux_m3_styles_controls(s,c);
	aux_m3_styles_containers(s,c);
	aux_m3_styles_components(s,c);
}

void aux_m3_styles_rebuild_fonts(void){
	if(aux_m3_styles_ready)aux_m3_styles_build(&aux_m3_current);
}

static void aux_m3_add(lv_obj_t*obj,const lv_style_t*style,lv_style_selector_t selector){
	lv_obj_add_style(obj,style,selector);
}

static void aux_m3_apply_button(lv_obj_t*obj){
	const aux_m3_styles*s=&aux_m3_style;
	aux_m3_add(obj,&s->button,0);
	aux_m3_add(obj,&s->pressed,LV_STATE_PRESSED);
	aux_m3_add(obj,&s->button_checked,LV_STATE_CHECKED);
	aux_m3_add(obj,&s->focus_ring,LV_STATE_FOCUS_KEY);
	aux_m3_add(obj,&s->button_disabled,LV_STATE_DISABLED);
}

static bool aux_m3_apply_container(lv_obj_t*obj,lv_obj_t*parent){
	const aux_m3_styles*s=&aux_m3_style;
	if(!lv_obj_check_type(obj,&lv_obj_class))return false;
#if LV_USE_TABVIEW
	if(lv_obj_check_type(parent,&lv_tabview_class)){
		if(lv_obj_get_child(parent,0)==obj)aux_m3_add(obj,&s->tab_bar,0);
		else aux_m3_add(obj,&s->plain,0);
		return true;
	}
#else
	(void)parent;
#endif
	aux_m3_add(obj,&s->plain,0);
	aux_m3_add(obj,&s->scrollbar,LV_PART_SCROLLBAR);
	return true;
}

static bool aux_m3_apply_buttons(lv_obj_t*obj,lv_obj_t*parent){
	const aux_m3_styles*s=&aux_m3_style;
#if LV_USE_BUTTON
	if(lv_obj_check_type(obj,&lv_button_class)){
#if LV_USE_TABVIEW
		lv_obj_t*view=lv_obj_get_parent(parent);
		if(view&&lv_obj_check_type(view,&lv_tabview_class)&&lv_obj_get_child(view,0)==parent){
			aux_m3_add(obj,&s->tab_button,0);
			aux_m3_add(obj,&s->state_layer_primary,LV_STATE_PRESSED);
			aux_m3_add(obj,&s->tab_button_checked,LV_STATE_CHECKED);
			return true;
		}
#else
		(void)parent;
#endif
		aux_m3_apply_button(obj);
		return true;
	}
#else
	(void)obj,(void)parent,(void)s;
#endif
#if LV_USE_MSGBOX
	if(lv_obj_check_type(obj,&lv_msgbox_footer_button_class)){
		aux_m3_apply_button(obj);
		aux_m3_add(obj,&s->button_text,0);
		aux_m3_add(obj,&s->state_layer_primary,LV_STATE_PRESSED);
		return true;
	}
	if(lv_obj_check_type(obj,&lv_msgbox_header_button_class)){
		aux_m3_apply_button(obj);
		aux_m3_add(obj,&s->button_icon,0);
		aux_m3_add(obj,&s->state_layer,LV_STATE_PRESSED);
		return true;
	}
#endif
#if LV_USE_LIST
	if(lv_obj_check_type(obj,&lv_list_button_class)){
		aux_m3_add(obj,&s->list_button,0);
		aux_m3_add(obj,&s->state_layer,LV_STATE_PRESSED);
		aux_m3_add(obj,&s->item_selected,LV_STATE_CHECKED);
		aux_m3_add(obj,&s->focus_ring,LV_STATE_FOCUS_KEY);
		return true;
	}
#endif
	return false;
}

#if LV_USE_TEXTAREA
static void aux_m3_textarea_ime_cb(lv_event_t *event)
{
	static lv_obj_t *last_obj;
	static uint32_t last_tick;
	lv_obj_t *obj = lv_event_get_current_target(event);
	lv_display_t *display = obj ? lv_obj_get_display(obj) : NULL;
	aux_lv_window *window = display ? aux_lv_window_for_display(display) : NULL;
	gui_window_client *client = window ? aux_lv_window_client(window) : NULL;
	char wm_path[GUI_WINDOW_PATH_MAX];
	uint32_t now;

	if (!client || gui_window_client_poll_fd(client) < 0)
		return;
	now = lv_tick_get();
	if (lv_event_get_code(event) == LV_EVENT_CLICKED &&
	    obj == last_obj && lv_tick_elaps(last_tick) < 80U)
		return;
	last_obj = obj;
	last_tick = now;
	if (gui_wm_client_path(client->caps.output_index, wm_path, sizeof(wm_path)) == 0)
		(void)gui_wm_client_ime_show(wm_path, aux_lv_window_id(window));
}
#endif

static bool aux_m3_apply_controls(lv_obj_t*obj){
	const aux_m3_styles*s=&aux_m3_style;
#if LV_USE_SWITCH
	if(lv_obj_check_type(obj,&lv_switch_class)){
		aux_m3_add(obj,&s->switch_main,0);
		aux_m3_add(obj,&s->switch_main_checked,LV_STATE_CHECKED);
		aux_m3_add(obj,&s->focus_ring,LV_STATE_FOCUS_KEY);
		aux_m3_add(obj,&s->switch_indicator,LV_PART_INDICATOR);
		aux_m3_add(obj,&s->switch_indicator,LV_PART_INDICATOR|LV_STATE_CHECKED);
		aux_m3_add(obj,&s->switch_knob,LV_PART_KNOB);
		aux_m3_add(obj,&s->switch_knob_checked,LV_PART_KNOB|LV_STATE_CHECKED);
		return true;
	}
#endif
#if LV_USE_SLIDER
	if(lv_obj_check_type(obj,&lv_slider_class)){
		aux_m3_add(obj,&s->track,0);
		aux_m3_add(obj,&s->focus_ring,LV_STATE_FOCUS_KEY);
		aux_m3_add(obj,&s->track_indicator,LV_PART_INDICATOR);
		aux_m3_add(obj,&s->slider_knob,LV_PART_KNOB);
		return true;
	}
#endif
#if LV_USE_BAR
	if(lv_obj_check_type(obj,&lv_bar_class)){
		aux_m3_add(obj,&s->track,0);
		aux_m3_add(obj,&s->track_indicator,LV_PART_INDICATOR);
		return true;
	}
#endif
#if LV_USE_CHECKBOX
	if(lv_obj_check_type(obj,&lv_checkbox_class)){
		aux_m3_add(obj,&s->checkbox,0);
		aux_m3_add(obj,&s->checkbox_box,LV_PART_INDICATOR);
		aux_m3_add(obj,&s->checkbox_box_checked,LV_PART_INDICATOR|LV_STATE_CHECKED);
		aux_m3_add(obj,&s->state_layer,LV_PART_INDICATOR|LV_STATE_PRESSED);
		return true;
	}
#endif
#if LV_USE_TEXTAREA
	if(lv_obj_check_type(obj,&lv_textarea_class)){
		aux_m3_add(obj,&s->field,0);
		aux_m3_add(obj,&s->field_focused,LV_STATE_FOCUSED);
		aux_m3_add(obj,&s->scrollbar,LV_PART_SCROLLBAR);
		aux_m3_add(obj,&s->field_placeholder,LV_PART_TEXTAREA_PLACEHOLDER);
		aux_m3_add(obj, &s->field_cursor, LV_PART_CURSOR | LV_STATE_FOCUSED);
		aux_m3_add(obj,&s->text_selected,LV_PART_SELECTED);
		lv_obj_add_event_cb(obj, aux_m3_textarea_ime_cb, LV_EVENT_CLICKED, NULL);
		lv_obj_add_event_cb(obj, aux_m3_textarea_ime_cb, LV_EVENT_FOCUSED, NULL);
		aux_m3_text_context_attach(obj);
		return true;
	}
#endif
#if LV_USE_DROPDOWN
	if(lv_obj_check_type(obj,&lv_dropdown_class)){
		aux_m3_add(obj,&s->field,0);
		aux_m3_add(obj,&s->field_focused,LV_STATE_FOCUSED);
		aux_m3_add(obj,&s->state_layer,LV_STATE_PRESSED);
		return true;
	}
	if(lv_obj_check_type(obj,&lv_dropdownlist_class)){
		aux_m3_add(obj,&s->menu_surface,0);
		aux_m3_add(obj,&s->scrollbar,LV_PART_SCROLLBAR);
		aux_m3_add(obj,&s->menu_selected,LV_PART_SELECTED|LV_STATE_CHECKED);
		aux_m3_add(obj,&s->state_layer,LV_PART_SELECTED|LV_STATE_PRESSED);
		return true;
	}
#endif
#if LV_USE_ROLLER
	if(lv_obj_check_type(obj,&lv_roller_class)){
		aux_m3_add(obj,&s->roller,0);
		aux_m3_add(obj,&s->menu_selected,LV_PART_SELECTED);
		return true;
	}
#endif
	return false;
}

static bool aux_m3_apply_views(lv_obj_t*obj){
	const aux_m3_styles*s=&aux_m3_style;
#if LV_USE_LIST
	if(lv_obj_check_type(obj,&lv_list_class)){
		aux_m3_add(obj,&s->list,0);
		aux_m3_add(obj,&s->scrollbar,LV_PART_SCROLLBAR);
		return true;
	}
	if(lv_obj_check_type(obj,&lv_list_text_class)){
		aux_m3_add(obj,&s->list_text,0);
		return true;
	}
#endif
#if LV_USE_MSGBOX
	if(lv_obj_check_type(obj,&lv_msgbox_backdrop_class)){
		aux_m3_add(obj,&s->scrim,0);
		return true;
	}
	if(lv_obj_check_type(obj,&lv_msgbox_class)){
		aux_m3_add(obj,&s->dialog,0);
		return true;
	}
	if(lv_obj_check_type(obj,&lv_msgbox_header_class)||lv_obj_check_type(obj,&lv_msgbox_footer_class)){
		aux_m3_add(obj,&s->plain,0);
		return true;
	}
	if(lv_obj_check_type(obj,&lv_msgbox_content_class)){
		aux_m3_add(obj,&s->plain,0);
		aux_m3_add(obj,&s->dialog_content,0);
		return true;
	}
#endif
#if LV_USE_CHART
	if(lv_obj_check_type(obj,&lv_chart_class)){
		aux_m3_add(obj,&s->chart,0);
		return true;
	}
#endif
#if LV_USE_TABLE
	if(lv_obj_check_type(obj,&lv_table_class)){
		aux_m3_add(obj,&s->table,0);
		aux_m3_add(obj,&s->scrollbar,LV_PART_SCROLLBAR);
		aux_m3_add(obj,&s->table_cell,LV_PART_ITEMS);
		aux_m3_add(obj,&s->state_layer,LV_PART_ITEMS|LV_STATE_PRESSED);
		return true;
	}
#endif
#if LV_USE_KEYBOARD
	if(lv_obj_check_type(obj,&lv_keyboard_class)){
		aux_m3_add(obj,&s->keyboard,0);
		aux_m3_add(obj,&s->key,LV_PART_ITEMS);
		aux_m3_add(obj,&s->key_checked,LV_PART_ITEMS|LV_STATE_CHECKED);
		aux_m3_add(obj,&s->pressed,LV_PART_ITEMS|LV_STATE_PRESSED);
		return true;
	}
#endif
#if LV_USE_BUTTONMATRIX
	if(lv_obj_check_type(obj,&lv_buttonmatrix_class)){
		aux_m3_add(obj,&s->plain,0);
		aux_m3_add(obj,&s->matrix,0);
		aux_m3_add(obj,&s->key,LV_PART_ITEMS);
		aux_m3_add(obj,&s->key_checked,LV_PART_ITEMS|LV_STATE_CHECKED);
		aux_m3_add(obj,&s->pressed,LV_PART_ITEMS|LV_STATE_PRESSED);
		return true;
	}
#endif
#if LV_USE_SPINNER
	if(lv_obj_check_type(obj,&lv_spinner_class)){
		aux_m3_add(obj,&s->arc,0);
		aux_m3_add(obj,&s->arc_indicator,LV_PART_INDICATOR);
		return true;
	}
#endif
#if LV_USE_ARC
	if(lv_obj_check_type(obj,&lv_arc_class)){
		aux_m3_add(obj,&s->arc,0);
		aux_m3_add(obj,&s->arc_indicator,LV_PART_INDICATOR);
		aux_m3_add(obj,&s->slider_knob,LV_PART_KNOB);
		return true;
	}
#endif
	return false;
}

/* Runs after the default theme, so these styles sit on top of its own. */
static void aux_m3_theme_apply(lv_theme_t*theme,lv_obj_t*obj){
	lv_obj_t*parent=lv_obj_get_parent(obj);
	(void)theme;
	if(!parent){
		aux_m3_add(obj,&aux_m3_style.screen,0);
		aux_m3_add(obj,&aux_m3_style.scrollbar,LV_PART_SCROLLBAR);
		return;
	}
	if(aux_m3_apply_container(obj,parent))return;
	if(aux_m3_apply_buttons(obj,parent))return;
	if(aux_m3_apply_controls(obj))return;
	(void)aux_m3_apply_views(obj);
}

static lv_theme_t*aux_m3_theme_finish(
	lv_display_t*display,const aux_m3_scheme*scheme,
	const lv_font_t*small,const lv_font_t*normal,const lv_font_t*large
){
	lv_theme_t*base;
	if(!display)display=lv_display_get_default();
	if(!display)return NULL;
	(void)aux_lv_fonts_init();
	aux_m3_current=*scheme;
	base=lv_theme_default_init(
		display,aux_m3_current.primary,aux_m3_current.secondary,
		aux_m3_current.dark,normal
	);
	aux_m3_styles_build(&aux_m3_current);
	aux_m3_theme.apply_cb=aux_m3_theme_apply;
	aux_m3_theme.parent=base;
	aux_m3_theme.user_data=NULL;
	aux_m3_theme.disp=display;
	aux_m3_theme.color_primary=aux_m3_current.primary;
	aux_m3_theme.color_secondary=aux_m3_current.secondary;
	aux_m3_theme.font_small=small;
	aux_m3_theme.font_normal=normal;
	aux_m3_theme.font_large=large;
	/* Bit 0 is the default theme's dark flag; aux_lv_fonts_apply reads it back. */
	aux_m3_theme.flags=aux_m3_current.dark?1U:0U;
	lv_display_set_theme(display,&aux_m3_theme);
	aux_m3_app_bar_refresh_theme();
	aux_m3_overlays_refresh_theme();
	lv_obj_report_style_change(NULL);
	return &aux_m3_theme;
}

lv_theme_t*aux_m3_theme_init(lv_display_t*display,shell_prefs_theme kind){
	aux_m3_scheme scheme;
	aux_m3_scheme_for(&scheme,kind);
	return aux_m3_theme_finish(
		display,&scheme,
		aux_lv_font_small(),aux_lv_font_normal(),aux_lv_font_large()
	);
}

static void aux_m3_pack_colors(aux_m3_scheme*scheme,const aux_theme_pack*pack){
	lv_color_t color;
#define AUX_M3_PACK_COLOR(token,field) \
	if(aux_theme_pack_color(pack,"md-sys-color-" token,&color)==0)scheme->field=color
	AUX_M3_PACK_COLOR("primary",primary);
	AUX_M3_PACK_COLOR("on-primary",on_primary);
	AUX_M3_PACK_COLOR("primary-container",primary_container);
	AUX_M3_PACK_COLOR("on-primary-container",on_primary_container);
	AUX_M3_PACK_COLOR("secondary",secondary);
	AUX_M3_PACK_COLOR("secondary-container",secondary_container);
	AUX_M3_PACK_COLOR("on-secondary-container",on_secondary_container);
	AUX_M3_PACK_COLOR("tertiary-container",tertiary_container);
	AUX_M3_PACK_COLOR("on-tertiary-container",on_tertiary_container);
	AUX_M3_PACK_COLOR("error",error);
	AUX_M3_PACK_COLOR("on-error",on_error);
	AUX_M3_PACK_COLOR("error-container",error_container);
	AUX_M3_PACK_COLOR("on-error-container",on_error_container);
	AUX_M3_PACK_COLOR("surface",surface);
	AUX_M3_PACK_COLOR("on-surface",on_surface);
	AUX_M3_PACK_COLOR("on-surface-variant",on_surface_variant);
	AUX_M3_PACK_COLOR("surface-container-lowest",surface_container_lowest);
	AUX_M3_PACK_COLOR("surface-container-low",surface_container_low);
	AUX_M3_PACK_COLOR("surface-container",surface_container);
	AUX_M3_PACK_COLOR("surface-container-high",surface_container_high);
	AUX_M3_PACK_COLOR("surface-container-highest",surface_container_highest);
	AUX_M3_PACK_COLOR("inverse-surface",inverse_surface);
	AUX_M3_PACK_COLOR("inverse-on-surface",inverse_on_surface);
	AUX_M3_PACK_COLOR("outline",outline);
	AUX_M3_PACK_COLOR("outline-variant",outline_variant);
	AUX_M3_PACK_COLOR("scrim",scrim);
#undef AUX_M3_PACK_COLOR
}

lv_theme_t*aux_m3_theme_init_pack(lv_display_t*display,const aux_theme_pack*pack){
	aux_m3_scheme scheme;
	if(!pack){errno=EINVAL;return NULL;}
	aux_m3_scheme_from(&scheme,aux_theme_pack_appearance(pack),aux_theme_pack_accent(pack));
	aux_m3_pack_colors(&scheme,pack);
	uint32_t small=aux_theme_pack_font_px(pack,0);
	uint32_t normal=aux_theme_pack_font_px(pack,1);
	uint32_t large=aux_theme_pack_font_px(pack,2);
	const char*family=aux_theme_pack_token(pack,"md-sys-font-family");
	bool mono=aux_theme_pack_mono(pack)||(family&&!strcmp(family,"mono"));
	return aux_m3_theme_finish(
		display,&scheme,
		mono?aux_lv_font_mono_px(small):aux_lv_font_px(small),
		mono?aux_lv_font_mono_px(normal):aux_lv_font_px(normal),
		mono?aux_lv_font_mono_px(large):aux_lv_font_px(large)
	);
}
