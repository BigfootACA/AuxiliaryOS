/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-xml-private.h"
#include<errno.h>
#include<string.h>

#define XML_STYLE_OPS_MAX 4U

static int xml_prop_add(
	xml_style_op*ops,size_t*count,lv_style_prop_t prop,lv_style_value_t value
){
	if(*count>=XML_STYLE_OPS_MAX){ errno=E2BIG;return -1; }
	ops[(*count)++]=(xml_style_op){.prop=prop,.value=value};
	return 0;
}

static int xml_style_bool(const char*text,lv_style_value_t*value){
	bool enabled;
	if(xml_parse_bool(text,&enabled)<0)return -1;
	*value=(lv_style_value_t){.num=enabled};
	return 0;
}

static int xml_style_opa_value(const char*text,lv_style_value_t*value){
	lv_opa_t opacity;
	if(xml_parse_opa(text,&opacity)<0)return -1;
	*value=(lv_style_value_t){.num=opacity};
	return 0;
}

static int xml_style_int_value(const char*text,lv_style_value_t*value){
	int32_t number;
	if(xml_parse_int(text,&number)<0)return -1;
	*value=(lv_style_value_t){.num=number};
	return 0;
}

static int xml_style_size_value(const char*text,lv_style_value_t*value){
	int32_t size;
	if(xml_parse_size(text,&size)<0)return -1;
	*value=(lv_style_value_t){.num=size};
	return 0;
}

static int xml_style_color_value(const char*text,lv_style_value_t*value){
	lv_color_t color;
	if(xml_parse_color(text,&color)<0)return -1;
	*value=(lv_style_value_t){.color=color};
	return 0;
}

static int xml_style_text_decor(const char*text,lv_style_value_t*value){
	lv_text_decor_t decor=LV_TEXT_DECOR_NONE;
	char buffer[48],*save=NULL;
	if(!text||strlen(text)>=sizeof(buffer)){ errno=EINVAL;return -1; }
	memcpy(buffer,text,strlen(text)+1);
	for(char*token=strtok_r(buffer," |,",&save);token;token=strtok_r(NULL," |,",&save)){
		if(!strcmp(token,"none"))decor=LV_TEXT_DECOR_NONE;
		else if(!strcmp(token,"underline"))decor|=LV_TEXT_DECOR_UNDERLINE;
		else if(!strcmp(token,"strikethrough"))decor|=LV_TEXT_DECOR_STRIKETHROUGH;
		else{ errno=EINVAL;return -1; }
	}
	*value=(lv_style_value_t){.num=decor};
	return 0;
}

static int xml_style_base_dir(const char*text,lv_style_value_t*value){
	lv_base_dir_t direction;
	if(!strcmp(text,"auto"))direction=LV_BASE_DIR_AUTO;
	else if(!strcmp(text,"ltr"))direction=LV_BASE_DIR_LTR;
	else if(!strcmp(text,"rtl"))direction=LV_BASE_DIR_RTL;
	else{ errno=EINVAL;return -1; }
	*value=(lv_style_value_t){.num=direction};
	return 0;
}

static int xml_style_grad_dir(const char*text,lv_style_value_t*value){
	lv_grad_dir_t direction;
	if(!strcmp(text,"none"))direction=LV_GRAD_DIR_NONE;
	else if(!strcmp(text,"hor"))direction=LV_GRAD_DIR_HOR;
	else if(!strcmp(text,"ver"))direction=LV_GRAD_DIR_VER;
	else{ errno=ENOTSUP;return -1; }
	*value=(lv_style_value_t){.num=direction};
	return 0;
}

static int xml_style_blend(const char*text,lv_style_value_t*value){
	lv_blend_mode_t mode;
	if(!strcmp(text,"normal"))mode=LV_BLEND_MODE_NORMAL;
	else if(!strcmp(text,"additive"))mode=LV_BLEND_MODE_ADDITIVE;
	else if(!strcmp(text,"subtractive"))mode=LV_BLEND_MODE_SUBTRACTIVE;
	else if(!strcmp(text,"multiply"))mode=LV_BLEND_MODE_MULTIPLY;
	else if(!strcmp(text,"difference")){ errno=ENOTSUP;return -1; }
	else{ errno=EINVAL;return -1; }
	*value=(lv_style_value_t){.num=mode};
	return 0;
}

static int xml_style_font(const char*text,lv_style_value_t*value){
	const lv_font_t*font=NULL;
	if(!strcmp(text,"lv_font_default")||!strcmp(text,"default"))font=lv_font_default();
#if LV_FONT_MONTSERRAT_14
	else if(!strcmp(text,"lv_montserrat_14")||!strcmp(text,"montserrat_14"))
		font=&lv_font_montserrat_14;
#endif
#if LV_FONT_MONTSERRAT_16
	else if(!strcmp(text,"lv_montserrat_16")||!strcmp(text,"montserrat_16"))
		font=&lv_font_montserrat_16;
#endif
#if LV_FONT_MONTSERRAT_20
	else if(!strcmp(text,"lv_montserrat_20")||!strcmp(text,"montserrat_20"))
		font=&lv_font_montserrat_20;
#endif
	else{ errno=ENOTSUP;return -1; }
	*value=(lv_style_value_t){.ptr=font};
	return 0;
}

static int xml_style_flex_flow(const char*text,lv_style_value_t*value){
	lv_flex_flow_t flow;
	if(xml_parse_flex_flow(text,&flow)<0)return -1;
	*value=(lv_style_value_t){.num=flow};
	return 0;
}

static int xml_style_flex_align(const char*text,lv_style_value_t*value){
	lv_flex_align_t align;
	if(xml_parse_flex_align(text,&align)<0)return -1;
	*value=(lv_style_value_t){.num=align};
	return 0;
}

static int xml_style_layout(const char*text,lv_style_value_t*value){
	uint32_t layout;
	if(xml_parse_layout(text,&layout)<0)return -1;
	*value=(lv_style_value_t){.num=layout};
	return 0;
}

static int xml_style_value(
	const char*name,const char*text,lv_style_value_t*value
){
	if(!strcmp(name,"width")||!strcmp(name,"min_width")||
	   !strcmp(name,"max_width")||!strcmp(name,"height")||
	   !strcmp(name,"min_height")||!strcmp(name,"max_height")||
	   !strcmp(name,"length")||!strcmp(name,"x")||!strcmp(name,"y"))
		return xml_style_size_value(text,value);
	if(!strcmp(name,"align")){
		lv_align_t align;
		if(xml_parse_align(text,&align)<0)return -1;
		*value=(lv_style_value_t){.num=align};return 0;
	}
	if(!strcmp(name,"radius")||!strcmp(name,"pad_top")||!strcmp(name,"pad_bottom")||
	   !strcmp(name,"pad_left")||!strcmp(name,"pad_right")||
	   !strcmp(name,"pad_row")||!strcmp(name,"pad_column")||
	   !strcmp(name,"margin_top")||!strcmp(name,"margin_bottom")||
	   !strcmp(name,"margin_left")||!strcmp(name,"margin_right")||
	   !strcmp(name,"border_width")||!strcmp(name,"outline_width")||
	   !strcmp(name,"outline_pad")||!strcmp(name,"shadow_width")||
	   !strcmp(name,"shadow_offset_x")||!strcmp(name,"shadow_offset_y")||
	   !strcmp(name,"shadow_spread")||!strcmp(name,"line_width")||
	   !strcmp(name,"line_dash_width")||!strcmp(name,"line_dash_gap")||
	   !strcmp(name,"arc_width")||!strcmp(name,"text_letter_space")||
	   !strcmp(name,"text_line_space")||!strcmp(name,"anim_duration")||
	   !strcmp(name,"transform_width")||!strcmp(name,"transform_height")||
	   !strcmp(name,"translate_x")||!strcmp(name,"translate_y")||
	   !strcmp(name,"transform_scale_x")||!strcmp(name,"transform_scale_y")||
	   !strcmp(name,"transform_rotation")||!strcmp(name,"transform_pivot_x")||
	   !strcmp(name,"transform_pivot_y")||!strcmp(name,"transform_skew_x")||
	   !strcmp(name,"transform_skew_y")||!strcmp(name,"rotary_sensitivity")||
	   !strcmp(name,"bg_main_stop")||!strcmp(name,"bg_grad_stop")||
	   !strcmp(name,"bg_main_opa")||!strcmp(name,"bg_grad_opa")||
	   !strcmp(name,"flex_grow"))
		return xml_style_int_value(text,value);
	if(!strcmp(name,"bg_color")||!strcmp(name,"bg_grad_color")||
	   !strcmp(name,"border_color")||!strcmp(name,"outline_color")||
	   !strcmp(name,"shadow_color")||!strcmp(name,"text_color")||
	   !strcmp(name,"line_color")||!strcmp(name,"arc_color")||
	   !strcmp(name,"image_recolor")||!strcmp(name,"bg_image_recolor"))
		return xml_style_color_value(text,value);
	if(!strcmp(name,"bg_opa")||!strcmp(name,"border_opa")||
	   !strcmp(name,"outline_opa")||!strcmp(name,"shadow_opa")||
	   !strcmp(name,"image_opa")||!strcmp(name,"image_recolor_opa")||
	   !strcmp(name,"bg_image_opa")||!strcmp(name,"bg_image_recolor_opa")||
	   !strcmp(name,"line_opa")||!strcmp(name,"arc_opa")||
	   !strcmp(name,"text_opa")||!strcmp(name,"opa")||
	   !strcmp(name,"opa_layered")||!strcmp(name,"color_filter_opa"))
		return xml_style_opa_value(text,value);
	if(!strcmp(name,"clip_corner")||!strcmp(name,"border_post")||
	   !strcmp(name,"line_rounded")||!strcmp(name,"arc_rounded")||
	   !strcmp(name,"bg_image_tiled"))
		return xml_style_bool(text,value);
	if(!strcmp(name,"text_align")){
		lv_text_align_t align;
		if(xml_parse_text_align(text,&align)<0)return -1;
		*value=(lv_style_value_t){.num=align};return 0;
	}
	if(!strcmp(name,"border_side")){
		lv_border_side_t side;
		if(xml_parse_border_side(text,&side)<0)return -1;
		*value=(lv_style_value_t){.num=side};return 0;
	}
	if(!strcmp(name,"text_decor"))return xml_style_text_decor(text,value);
	if(!strcmp(name,"base_dir"))return xml_style_base_dir(text,value);
	if(!strcmp(name,"bg_grad_dir"))return xml_style_grad_dir(text,value);
	if(!strcmp(name,"blend_mode"))return xml_style_blend(text,value);
	if(!strcmp(name,"text_font"))return xml_style_font(text,value);
	if(!strcmp(name,"flex_flow"))return xml_style_flex_flow(text,value);
	if(!strcmp(name,"flex_main_place")||!strcmp(name,"flex_cross_place")||
	   !strcmp(name,"flex_track_place"))return xml_style_flex_align(text,value);
	if(!strcmp(name,"layout"))return xml_style_layout(text,value);
	errno=ENOTSUP;
	return -1;
}

static int xml_style_ops(
	const char*name,const char*text,bool*remove,xml_style_op*ops,size_t*count
){
	lv_style_value_t value={0};
	int32_t number=0;
	*count=0;
	if(!name||!text||!remove||!ops||!count){ errno=EINVAL;return -1; }
	*remove=!strcmp(text,"remove");
	if(!strcmp(name,"pad_all")||!strcmp(name,"pad_hor")||!strcmp(name,"pad_ver")){
		if(!*remove&&xml_parse_int(text,&number)<0)return -1;
		value.num=number;
		if(!strcmp(name,"pad_all")||!strcmp(name,"pad_ver")){
			if(xml_prop_add(ops,count,LV_STYLE_PAD_TOP,value)<0)return -1;
			if(xml_prop_add(ops,count,LV_STYLE_PAD_BOTTOM,value)<0)return -1;
		}
		if(!strcmp(name,"pad_all")||!strcmp(name,"pad_hor")){
			if(xml_prop_add(ops,count,LV_STYLE_PAD_LEFT,value)<0)return -1;
			if(xml_prop_add(ops,count,LV_STYLE_PAD_RIGHT,value)<0)return -1;
		}
		return 0;
	}
	if(!strcmp(name,"margin_all")||!strcmp(name,"margin_hor")||
	   !strcmp(name,"margin_ver")){
		if(!*remove&&xml_parse_int(text,&number)<0)return -1;
		value.num=number;
		if(!strcmp(name,"margin_all")||!strcmp(name,"margin_ver")){
			if(xml_prop_add(ops,count,LV_STYLE_MARGIN_TOP,value)<0)return -1;
			if(xml_prop_add(ops,count,LV_STYLE_MARGIN_BOTTOM,value)<0)return -1;
		}
		if(!strcmp(name,"margin_all")||!strcmp(name,"margin_hor")){
			if(xml_prop_add(ops,count,LV_STYLE_MARGIN_LEFT,value)<0)return -1;
			if(xml_prop_add(ops,count,LV_STYLE_MARGIN_RIGHT,value)<0)return -1;
		}
		return 0;
	}
	if(!*remove&&xml_style_value(name,text,&value)<0)return -1;

#define STYLE_OP(prop_name,id) if(!strcmp(name,prop_name))\
	return xml_prop_add(ops,count,id,value)
	STYLE_OP("width",LV_STYLE_WIDTH);
	STYLE_OP("min_width",LV_STYLE_MIN_WIDTH);
	STYLE_OP("max_width",LV_STYLE_MAX_WIDTH);
	STYLE_OP("height",LV_STYLE_HEIGHT);
	STYLE_OP("min_height",LV_STYLE_MIN_HEIGHT);
	STYLE_OP("max_height",LV_STYLE_MAX_HEIGHT);
	STYLE_OP("length",LV_STYLE_LENGTH);
	STYLE_OP("x",LV_STYLE_X);
	STYLE_OP("y",LV_STYLE_Y);
	STYLE_OP("align",LV_STYLE_ALIGN);
	STYLE_OP("radius",LV_STYLE_RADIUS);
	STYLE_OP("pad_top",LV_STYLE_PAD_TOP);
	STYLE_OP("pad_bottom",LV_STYLE_PAD_BOTTOM);
	STYLE_OP("pad_left",LV_STYLE_PAD_LEFT);
	STYLE_OP("pad_right",LV_STYLE_PAD_RIGHT);
	STYLE_OP("pad_row",LV_STYLE_PAD_ROW);
	STYLE_OP("pad_column",LV_STYLE_PAD_COLUMN);
	STYLE_OP("layout",LV_STYLE_LAYOUT);
	STYLE_OP("margin_top",LV_STYLE_MARGIN_TOP);
	STYLE_OP("margin_bottom",LV_STYLE_MARGIN_BOTTOM);
	STYLE_OP("margin_left",LV_STYLE_MARGIN_LEFT);
	STYLE_OP("margin_right",LV_STYLE_MARGIN_RIGHT);
	STYLE_OP("bg_color",LV_STYLE_BG_COLOR);
	STYLE_OP("bg_opa",LV_STYLE_BG_OPA);
	STYLE_OP("bg_grad_dir",LV_STYLE_BG_GRAD_DIR);
	STYLE_OP("bg_main_stop",LV_STYLE_BG_MAIN_STOP);
	STYLE_OP("bg_grad_stop",LV_STYLE_BG_GRAD_STOP);
	STYLE_OP("bg_grad_color",LV_STYLE_BG_GRAD_COLOR);
	STYLE_OP("bg_main_opa",LV_STYLE_BG_MAIN_OPA);
	STYLE_OP("bg_grad_opa",LV_STYLE_BG_GRAD_OPA);
	STYLE_OP("base_dir",LV_STYLE_BASE_DIR);
	STYLE_OP("bg_image_opa",LV_STYLE_BG_IMAGE_OPA);
	STYLE_OP("bg_image_recolor",LV_STYLE_BG_IMAGE_RECOLOR);
	STYLE_OP("bg_image_recolor_opa",LV_STYLE_BG_IMAGE_RECOLOR_OPA);
	STYLE_OP("bg_image_tiled",LV_STYLE_BG_IMAGE_TILED);
	STYLE_OP("clip_corner",LV_STYLE_CLIP_CORNER);
	STYLE_OP("border_width",LV_STYLE_BORDER_WIDTH);
	STYLE_OP("border_color",LV_STYLE_BORDER_COLOR);
	STYLE_OP("border_opa",LV_STYLE_BORDER_OPA);
	STYLE_OP("border_side",LV_STYLE_BORDER_SIDE);
	STYLE_OP("border_post",LV_STYLE_BORDER_POST);
	STYLE_OP("outline_width",LV_STYLE_OUTLINE_WIDTH);
	STYLE_OP("outline_color",LV_STYLE_OUTLINE_COLOR);
	STYLE_OP("outline_opa",LV_STYLE_OUTLINE_OPA);
	STYLE_OP("outline_pad",LV_STYLE_OUTLINE_PAD);
	STYLE_OP("shadow_width",LV_STYLE_SHADOW_WIDTH);
	STYLE_OP("shadow_color",LV_STYLE_SHADOW_COLOR);
	STYLE_OP("shadow_opa",LV_STYLE_SHADOW_OPA);
	STYLE_OP("shadow_offset_x",LV_STYLE_SHADOW_OFFSET_X);
	STYLE_OP("shadow_offset_y",LV_STYLE_SHADOW_OFFSET_Y);
	STYLE_OP("shadow_spread",LV_STYLE_SHADOW_SPREAD);
	STYLE_OP("image_opa",LV_STYLE_IMAGE_OPA);
	STYLE_OP("image_recolor",LV_STYLE_IMAGE_RECOLOR);
	STYLE_OP("image_recolor_opa",LV_STYLE_IMAGE_RECOLOR_OPA);
	STYLE_OP("line_width",LV_STYLE_LINE_WIDTH);
	STYLE_OP("line_dash_width",LV_STYLE_LINE_DASH_WIDTH);
	STYLE_OP("line_dash_gap",LV_STYLE_LINE_DASH_GAP);
	STYLE_OP("line_rounded",LV_STYLE_LINE_ROUNDED);
	STYLE_OP("line_color",LV_STYLE_LINE_COLOR);
	STYLE_OP("line_opa",LV_STYLE_LINE_OPA);
	STYLE_OP("arc_width",LV_STYLE_ARC_WIDTH);
	STYLE_OP("arc_rounded",LV_STYLE_ARC_ROUNDED);
	STYLE_OP("arc_color",LV_STYLE_ARC_COLOR);
	STYLE_OP("arc_opa",LV_STYLE_ARC_OPA);
	STYLE_OP("text_color",LV_STYLE_TEXT_COLOR);
	STYLE_OP("text_opa",LV_STYLE_TEXT_OPA);
	STYLE_OP("text_font",LV_STYLE_TEXT_FONT);
	STYLE_OP("text_letter_space",LV_STYLE_TEXT_LETTER_SPACE);
	STYLE_OP("text_line_space",LV_STYLE_TEXT_LINE_SPACE);
	STYLE_OP("text_decor",LV_STYLE_TEXT_DECOR);
	STYLE_OP("text_align",LV_STYLE_TEXT_ALIGN);
	STYLE_OP("opa",LV_STYLE_OPA);
	STYLE_OP("opa_layered",LV_STYLE_OPA_LAYERED);
	STYLE_OP("color_filter_opa",LV_STYLE_COLOR_FILTER_OPA);
	STYLE_OP("anim_duration",LV_STYLE_ANIM_DURATION);
	STYLE_OP("blend_mode",LV_STYLE_BLEND_MODE);
	STYLE_OP("transform_width",LV_STYLE_TRANSFORM_WIDTH);
	STYLE_OP("transform_height",LV_STYLE_TRANSFORM_HEIGHT);
	STYLE_OP("translate_x",LV_STYLE_TRANSLATE_X);
	STYLE_OP("translate_y",LV_STYLE_TRANSLATE_Y);
	STYLE_OP("transform_scale_x",LV_STYLE_TRANSFORM_SCALE_X);
	STYLE_OP("transform_scale_y",LV_STYLE_TRANSFORM_SCALE_Y);
	STYLE_OP("transform_rotation",LV_STYLE_TRANSFORM_ROTATION);
	STYLE_OP("transform_pivot_x",LV_STYLE_TRANSFORM_PIVOT_X);
	STYLE_OP("transform_pivot_y",LV_STYLE_TRANSFORM_PIVOT_Y);
	STYLE_OP("transform_skew_x",LV_STYLE_TRANSFORM_SKEW_X);
	STYLE_OP("transform_skew_y",LV_STYLE_TRANSFORM_SKEW_Y);
	STYLE_OP("rotary_sensitivity",LV_STYLE_ROTARY_SENSITIVITY);
	STYLE_OP("flex_flow",LV_STYLE_FLEX_FLOW);
	STYLE_OP("flex_main_place",LV_STYLE_FLEX_MAIN_PLACE);
	STYLE_OP("flex_cross_place",LV_STYLE_FLEX_CROSS_PLACE);
	STYLE_OP("flex_track_place",LV_STYLE_FLEX_TRACK_PLACE);
	STYLE_OP("flex_grow",LV_STYLE_FLEX_GROW);
#undef STYLE_OP
	errno=ENOTSUP;
	return -1;
}

int xml_style_set(lv_style_t*style,const char*name,const char*text){
	xml_style_op ops[XML_STYLE_OPS_MAX];
	size_t count;
	bool remove;
	if(!style||!name||!text||xml_style_ops(name,text,&remove,ops,&count)<0)return -1;
	for(size_t index=0;index<count;index++){
		if(remove)lv_style_remove_prop(style,ops[index].prop);
		else lv_style_set_prop(style,ops[index].prop,ops[index].value);
	}
	return 0;
}

static bool xml_state_name(const char*text){
	static const char*names[]={
		"default","pressed","checked","scrolled","focused","focus_key",
		"edited","hovered","disabled",
	};
	for(size_t index=0;index<sizeof(names)/sizeof(*names);index++)
		if(!strcmp(text,names[index]))return true;
	return false;
}

static bool xml_part_name(const char*text){
	static const char*names[]={
		"main","scrollbar","indicator","knob","selected","items","cursor",
	};
	for(size_t index=0;index<sizeof(names)/sizeof(*names);index++)
		if(!strcmp(text,names[index]))return true;
	return false;
}

int xml_style_selector(const char*text,lv_style_selector_t*selector){
	char buffer[96],*save=NULL;
	lv_style_selector_t result=0;
	bool matched=false;
	if(!text||!selector){ errno=EINVAL;return -1; }
	if(!text[0]||text[0]==':'||text[strlen(text)-1]==':'||strstr(text,"::")){
		errno=EINVAL;
		return -1;
	}
	if(strlen(text)>=sizeof(buffer)){ errno=E2BIG;return -1; }
	memcpy(buffer,text,strlen(text)+1);
	for(char*token=strtok_r(buffer,":",&save);token;token=strtok_r(NULL,":",&save)){
		if(xml_state_name(token))result|=xml_parse_state(token);
		else if(xml_part_name(token))result|=xml_parse_part(token);
		else{ errno=ENOTSUP;return -1; }
		matched=true;
	}
	if(!matched){ errno=EINVAL;return -1; }
	*selector=result;
	return 0;
}

int xml_style_attr(
	aux_lv_xml_doc*doc,lv_obj_t*obj,const char*attribute,const char*text
){
	xml_style_op ops[XML_STYLE_OPS_MAX];
	char name[64];
	const char*colon;
	const char*value;
	lv_style_selector_t selector=0;
	size_t length,count;
	bool remove;
	if(!doc||!obj||!attribute||!text||strncmp(attribute,"style_",6)){ errno=EINVAL;return -1; }
	colon=strchr(attribute+6,':');
	length=colon?(size_t)(colon-(attribute+6)):strlen(attribute+6);
	if(!length||length>=sizeof(name)){ errno=E2BIG;return -1; }
	memcpy(name,attribute+6,length);name[length]=0;
	if(colon&&xml_style_selector(colon+1,&selector)<0)return -1;
	value = xml_value(doc, text);
	if (!value)
		return -1;
	if(xml_style_ops(name,value,&remove,ops,&count)<0)return -1;
	for(size_t index=0;index<count;index++){
		if(remove)lv_obj_remove_local_style_prop(obj,ops[index].prop,selector);
		else lv_obj_set_local_style_prop(obj,ops[index].prop,ops[index].value,selector);
	}
	return 0;
}
