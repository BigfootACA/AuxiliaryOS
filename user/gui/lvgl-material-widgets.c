/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-material-private.h"
#include<gui/lvgl-fonts.h>
#include<string.h>

/* A layout box inside a component: invisible, and taps reach the component. */
static lv_obj_t*aux_m3_box(lv_obj_t*parent,lv_flex_flow_t flow){
	lv_obj_t*box=lv_obj_create(parent);
	lv_obj_remove_flag(box,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(box,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(box,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_set_size(box,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(box,flow);
	lv_obj_set_flex_align(box,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	return box;
}

/* Plain objects stay out of the keyboard's way; a component row joins it. */
static void aux_m3_focusable(lv_obj_t*obj){
	lv_group_t*group=lv_group_get_default();
	if(group){
		lv_obj_add_flag(obj,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
		lv_group_add_obj(group,obj);
	}
}

static const lv_font_t*aux_m3_role_font(aux_m3_text_role role){
	switch(role){
		case AUX_M3_TEXT_HEADLINE:return aux_lv_font_px(28);
		case AUX_M3_TEXT_TITLE:return aux_lv_font_px(22);
		case AUX_M3_TEXT_TITLE_MEDIUM:return aux_lv_font_px(16);
		case AUX_M3_TEXT_BODY:return aux_lv_font_px(16);
		case AUX_M3_TEXT_BODY_SMALL:return aux_lv_font_px(14);
		case AUX_M3_TEXT_LABEL:return aux_lv_font_px(14);
	}
	return aux_lv_font_normal();
}

void aux_m3_text_set_role(lv_obj_t*label,aux_m3_text_role role){
	if(label)lv_obj_set_style_text_font(label,aux_m3_role_font(role),0);
}

void aux_m3_text_set_variant(lv_obj_t*label){
	if(label)lv_obj_add_style(label,&aux_m3_styles_get()->text_variant,0);
}

lv_obj_t*aux_m3_text(lv_obj_t*parent,aux_m3_text_role role,const char*text){
	lv_obj_t*label=lv_label_create(parent);
	lv_label_set_text(label,text?text:"");
	aux_m3_text_set_role(label,role);
	return label;
}

static const lv_style_t*aux_m3_kind_style(const aux_m3_styles*s,aux_m3_button_kind kind){
	switch(kind){
		case AUX_M3_BUTTON_FILLED:return NULL;
		case AUX_M3_BUTTON_TONAL:return &s->button_tonal;
		case AUX_M3_BUTTON_OUTLINED:return &s->button_outlined;
		case AUX_M3_BUTTON_TEXT:return &s->button_text;
		case AUX_M3_BUTTON_ELEVATED:return &s->button_elevated;
		case AUX_M3_BUTTON_ICON:return &s->button_icon;
		case AUX_M3_BUTTON_ERROR:return &s->button_error;
	}
	return NULL;
}

/* Transparent kinds show the press as a tinted layer, not by darkening a fill. */
static const lv_style_t*aux_m3_kind_layer(const aux_m3_styles*s,aux_m3_button_kind kind){
	switch(kind){
		case AUX_M3_BUTTON_OUTLINED:
		case AUX_M3_BUTTON_TEXT:return &s->state_layer_primary;
		case AUX_M3_BUTTON_ICON:return &s->state_layer;
		default:return NULL;
	}
}

void aux_m3_button_set_kind(lv_obj_t*button,aux_m3_button_kind kind){
	const aux_m3_styles*s=aux_m3_styles_get();
	const lv_style_t*style,*layer;
	if(!button)return;
	for(int other=AUX_M3_BUTTON_FILLED;other<=AUX_M3_BUTTON_ERROR;other++){
		if((style=aux_m3_kind_style(s,(aux_m3_button_kind)other)))
			lv_obj_remove_style(button,style,LV_PART_ANY|LV_STATE_ANY);
		if((layer=aux_m3_kind_layer(s,(aux_m3_button_kind)other)))
			lv_obj_remove_style(button,layer,LV_PART_ANY|LV_STATE_ANY);
	}
	lv_obj_remove_style(button,&s->button_disabled_clear,LV_PART_ANY|LV_STATE_ANY);
	if((style=aux_m3_kind_style(s,kind)))lv_obj_add_style(button,style,0);
	if((layer=aux_m3_kind_layer(s,kind))){
		lv_obj_add_style(button,layer,LV_STATE_PRESSED);
		lv_obj_add_style(button,&s->button_disabled_clear,LV_STATE_DISABLED);
	}
}

lv_obj_t*aux_m3_button(
	lv_obj_t*parent,aux_m3_button_kind kind,const char*icon,const char*label
){
	lv_obj_t*button=lv_button_create(parent);
	lv_obj_set_flex_flow(button,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(button,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	if(icon)lv_label_set_text(lv_label_create(button),icon);
	if(label&&kind!=AUX_M3_BUTTON_ICON)lv_label_set_text(lv_label_create(button),label);
	aux_m3_button_set_kind(button,kind);
	return button;
}

lv_obj_t*aux_m3_button_label(lv_obj_t*button){
	int32_t count=button?(int32_t)lv_obj_get_child_count(button):0;
	lv_obj_t*last=count?lv_obj_get_child(button,count-1):NULL;
	return last&&lv_obj_check_type(last,&lv_label_class)?last:NULL;
}

lv_obj_t*aux_m3_card(lv_obj_t*parent,aux_m3_card_kind kind){
	const aux_m3_styles*s=aux_m3_styles_get();
	lv_obj_t*card=lv_obj_create(parent);
	const lv_style_t*style=&s->card_filled;
	if(kind==AUX_M3_CARD_OUTLINED)style=&s->card_outlined;
	else if(kind==AUX_M3_CARD_ELEVATED)style=&s->card_elevated;
	lv_obj_add_style(card,style,0);
	lv_obj_remove_flag(card,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_size(card,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(card,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(card,aux_m3_dp(8),0);
	return card;
}

lv_obj_t*aux_m3_app_bar(lv_obj_t*parent,const char*navigation_icon,const char*title){
	lv_obj_t*bar=aux_m3_box(parent,LV_FLEX_FLOW_ROW);
	lv_obj_t*label,*actions;
	lv_obj_add_style(bar,&aux_m3_styles_get()->app_bar,0);
	lv_obj_set_size(bar,LV_PCT(100),aux_m3_dp(64));
	if(navigation_icon)(void)aux_m3_button(bar,AUX_M3_BUTTON_ICON,navigation_icon,NULL);
	label=aux_m3_text(bar,AUX_M3_TEXT_TITLE,title);
	lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(label,1);
	if(!navigation_icon)lv_obj_set_style_pad_left(label,aux_m3_dp(8),0);
	actions=aux_m3_box(bar,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(actions,aux_m3_dp(4),0);
	return bar;
}

lv_obj_t*aux_m3_app_bar_navigation(lv_obj_t*bar){
	return bar&&lv_obj_get_child_count(bar)==3U?lv_obj_get_child(bar,0):NULL;
}

lv_obj_t*aux_m3_app_bar_title(lv_obj_t*bar){
	return bar?lv_obj_get_child(bar,-2):NULL;
}

lv_obj_t*aux_m3_app_bar_action(lv_obj_t*bar,const char*icon,const char*label){
	lv_obj_t*actions=bar?lv_obj_get_child(bar,-1):NULL;
	if(!actions)return NULL;
	return aux_m3_button(actions,label?AUX_M3_BUTTON_TEXT:AUX_M3_BUTTON_ICON,icon,label);
}

lv_obj_t*aux_m3_page(lv_obj_t*parent){
	lv_obj_t*page=lv_obj_create(parent);
	lv_obj_set_width(page,LV_PCT(100));
	lv_obj_set_flex_grow(page,1);
	lv_obj_set_flex_flow(page,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_hor(page,aux_m3_dp(16),0);
	lv_obj_set_style_pad_bottom(page,aux_m3_dp(16),0);
	lv_obj_set_style_pad_row(page,aux_m3_dp(8),0);
	lv_obj_set_scroll_dir(page,LV_DIR_VER);
	lv_obj_set_scrollbar_mode(page,LV_SCROLLBAR_MODE_ACTIVE);
	lv_obj_remove_flag(page,LV_OBJ_FLAG_CLICKABLE);
	return page;
}

lv_obj_t*aux_m3_list(lv_obj_t*parent){
	lv_obj_t*list=lv_obj_create(parent);
	lv_obj_add_style(list,&aux_m3_styles_get()->group,0);
	lv_obj_set_size(list,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(list,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(list,LV_OBJ_FLAG_CLICKABLE);
	return list;
}

/* Children: [icon,] text column (headline, supporting), trailing row. */
static lv_obj_t*aux_m3_list_item_text(lv_obj_t*item){
	return item?lv_obj_get_child(item,-2):NULL;
}

lv_obj_t*aux_m3_list_item(
	lv_obj_t*parent,const char*icon,const char*headline,const char*supporting
){
	const aux_m3_styles*s=aux_m3_styles_get();
	lv_obj_t*item=lv_obj_create(parent);
	lv_obj_t*text,*label;
	lv_obj_add_style(item,&s->item,0);
	lv_obj_add_style(item,&s->state_layer,LV_STATE_PRESSED);
	lv_obj_add_style(item,&s->item_selected,LV_STATE_CHECKED);
	lv_obj_add_style(item,&s->focus_ring,LV_STATE_FOCUS_KEY);
	lv_obj_set_size(item,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(item,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(item,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(item,LV_OBJ_FLAG_SCROLLABLE);
	aux_m3_focusable(item);
	if(icon){
		/* Glyphs differ in width; a fixed box keeps the text column aligned. */
		label=aux_m3_text(item,AUX_M3_TEXT_TITLE,icon);
		aux_m3_text_set_variant(label);
		lv_obj_set_width(label,aux_m3_dp(24));
		lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
	}
	text=aux_m3_box(item,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(text,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START);
	lv_obj_set_flex_grow(text,1);
	lv_obj_set_style_pad_row(text,aux_m3_dp(2),0);
	label=aux_m3_text(text,AUX_M3_TEXT_BODY,headline);
	lv_obj_set_width(label,LV_PCT(100));
	label=aux_m3_text(text,AUX_M3_TEXT_BODY_SMALL,NULL);
	lv_obj_set_width(label,LV_PCT(100));
	aux_m3_text_set_variant(label);
	(void)aux_m3_box(item,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(lv_obj_get_child(item,-1),aux_m3_dp(8),0);
	aux_m3_list_item_set_supporting(item,supporting);
	return item;
}

lv_obj_t*aux_m3_list_item_trailing(lv_obj_t*item){
	return item?lv_obj_get_child(item,-1):NULL;
}

void aux_m3_list_item_set_headline(lv_obj_t*item,const char*headline){
	lv_obj_t*text=aux_m3_list_item_text(item);
	if(text)lv_label_set_text(lv_obj_get_child(text,0),headline?headline:"");
}

void aux_m3_list_item_set_supporting(lv_obj_t*item,const char*supporting){
	lv_obj_t*text=aux_m3_list_item_text(item);
	lv_obj_t*label=text?lv_obj_get_child(text,1):NULL;
	if(!label)return;
	/*
	 * One and two line items have Material's fixed heights. A flex row sized
	 * to content centres its children before a minimum height grows it, so
	 * only an item with more lines than that takes its content's height.
	 */
	if(supporting&&supporting[0]){
		lv_label_set_text(label,supporting);
		lv_obj_remove_flag(label,LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_height(item,strchr(supporting,'\n')?LV_SIZE_CONTENT:aux_m3_dp(72));
	}else{
		lv_label_set_text(label,"");
		lv_obj_add_flag(label,LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_height(item,aux_m3_dp(56));
	}
}

lv_obj_t*aux_m3_list_item_value(lv_obj_t*item,const char*value){
	lv_obj_t*trailing=aux_m3_list_item_trailing(item);
	lv_obj_t*label;
	if(!trailing)return NULL;
	label=aux_m3_text(trailing,AUX_M3_TEXT_BODY_SMALL,value);
	aux_m3_text_set_variant(label);
	return label;
}

static void aux_m3_item_toggle(lv_event_t*event){
	lv_obj_t*control=lv_event_get_user_data(event);
	if(lv_obj_has_state(control,LV_STATE_DISABLED))return;
	if(lv_obj_has_state(control,LV_STATE_CHECKED))lv_obj_remove_state(control,LV_STATE_CHECKED);
	else lv_obj_add_state(control,LV_STATE_CHECKED);
	lv_obj_send_event(control,LV_EVENT_VALUE_CHANGED,NULL);
}

lv_obj_t*aux_m3_list_item_switch(lv_obj_t*item,bool checked){
	lv_obj_t*trailing=aux_m3_list_item_trailing(item);
	lv_obj_t*control;
	if(!trailing)return NULL;
	control=lv_switch_create(trailing);
	/* The item takes the tap, so the switch and the text toggle alike. */
	lv_obj_remove_flag(control,LV_OBJ_FLAG_CLICKABLE);
	if(checked)lv_obj_add_state(control,LV_STATE_CHECKED);
	lv_obj_add_event_cb(item,aux_m3_item_toggle,LV_EVENT_CLICKED,control);
	return control;
}

lv_obj_t*aux_m3_list_item_chevron(lv_obj_t*item){
	lv_obj_t*trailing=aux_m3_list_item_trailing(item);
	lv_obj_t*label;
	if(!trailing)return NULL;
	label=aux_m3_text(trailing,AUX_M3_TEXT_BODY,LV_SYMBOL_RIGHT);
	aux_m3_text_set_variant(label);
	return label;
}

void aux_m3_list_item_set_selected(lv_obj_t*item,bool selected){
	if(!item)return;
	if(selected)lv_obj_add_state(item,LV_STATE_CHECKED);
	else lv_obj_remove_state(item,LV_STATE_CHECKED);
}

lv_obj_t*aux_m3_tile(lv_obj_t*parent,const char*icon,const char*label){
	const aux_m3_styles*s=aux_m3_styles_get();
	const lv_font_t*font=aux_m3_role_font(AUX_M3_TEXT_BODY_SMALL);
	lv_obj_t*tile=lv_obj_create(parent);
	lv_obj_t*text;
	lv_obj_add_style(tile,&s->item,0);
	lv_obj_add_style(tile,&s->state_layer,LV_STATE_PRESSED);
	lv_obj_add_style(tile,&s->item_selected,LV_STATE_CHECKED);
	lv_obj_add_style(tile,&s->focus_ring,LV_STATE_FOCUS_KEY);
	lv_obj_set_size(tile,aux_m3_dp(112),aux_m3_dp(112));
	lv_obj_set_style_pad_all(tile,aux_m3_dp(8),0);
	lv_obj_set_style_pad_row(tile,aux_m3_dp(6),0);
	lv_obj_set_flex_flow(tile,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(tile,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(tile,LV_OBJ_FLAG_SCROLLABLE);
	aux_m3_focusable(tile);
	text=lv_label_create(tile);
	lv_label_set_text(text,icon?icon:"");
	lv_obj_set_style_text_font(text,aux_lv_font_px(36),0);
	text=aux_m3_text(tile,AUX_M3_TEXT_BODY_SMALL,label);
	lv_obj_set_width(text,LV_PCT(100));
	/* Two lines at most; a longer name ends in an ellipsis. */
	lv_obj_set_height(text,2*lv_font_get_line_height(font));
	lv_obj_set_style_text_align(text,LV_TEXT_ALIGN_CENTER,0);
	lv_label_set_long_mode(text,LV_LABEL_LONG_DOT);
	return tile;
}

lv_obj_t*aux_m3_section(lv_obj_t*parent,const char*title){
	lv_obj_t*label=lv_label_create(parent);
	lv_label_set_text(label,title?title:"");
	lv_obj_add_style(label,&aux_m3_styles_get()->section,0);
	return label;
}

lv_obj_t*aux_m3_divider(lv_obj_t*parent){
	lv_obj_t*line=lv_obj_create(parent);
	lv_obj_add_style(line,&aux_m3_styles_get()->divider,0);
	lv_obj_set_width(line,LV_PCT(100));
	lv_obj_remove_flag(line,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(line,LV_OBJ_FLAG_SCROLLABLE);
	return line;
}

lv_obj_t*aux_m3_chip(lv_obj_t*parent,const char*icon,const char*label,bool checkable){
	const aux_m3_styles*s=aux_m3_styles_get();
	lv_obj_t*chip=aux_m3_button(parent,AUX_M3_BUTTON_TEXT,icon,label);
	lv_obj_add_style(chip,&s->chip,0);
	lv_obj_add_style(chip,&s->state_layer,LV_STATE_PRESSED);
	lv_obj_add_style(chip,&s->chip_checked,LV_STATE_CHECKED);
	if(checkable)lv_obj_add_flag(chip,LV_OBJ_FLAG_CHECKABLE);
	return chip;
}

lv_obj_t*aux_m3_text_field(lv_obj_t*parent,const char*label,const char*placeholder){
	lv_obj_t*field=aux_m3_box(parent,LV_FLEX_FLOW_COLUMN);
	lv_obj_t*input,*caption;
	lv_obj_set_width(field,LV_PCT(100));
	lv_obj_set_flex_align(field,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START);
	lv_obj_set_style_pad_row(field,aux_m3_dp(4),0);
	caption=aux_m3_text(field,AUX_M3_TEXT_BODY_SMALL,label);
	aux_m3_text_set_variant(caption);
	if(!label)lv_obj_add_flag(caption,LV_OBJ_FLAG_HIDDEN);
	input=lv_textarea_create(field);
	lv_textarea_set_one_line(input,true);
	lv_obj_set_width(input,LV_PCT(100));
	aux_m3_focusable(input);
	if(placeholder)lv_textarea_set_placeholder_text(input,placeholder);
	return field;
}

lv_obj_t*aux_m3_text_field_input(lv_obj_t*field){
	return field?lv_obj_get_child(field,1):NULL;
}

lv_obj_t*aux_m3_nav_drawer(lv_obj_t*parent){
	lv_obj_t*drawer=lv_obj_create(parent);
	lv_obj_add_style(drawer,&aux_m3_styles_get()->drawer,0);
	lv_obj_set_size(drawer,aux_m3_dp(240),LV_PCT(100));
	lv_obj_set_flex_flow(drawer,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(drawer,LV_DIR_VER);
	lv_obj_remove_flag(drawer,LV_OBJ_FLAG_CLICKABLE);
	return drawer;
}

lv_obj_t*aux_m3_nav_drawer_item(lv_obj_t*drawer,const char*icon,const char*label){
	const aux_m3_styles*s=aux_m3_styles_get();
	lv_obj_t*item=lv_obj_create(drawer);
	lv_obj_t*text;
	lv_obj_add_style(item,&s->drawer_item,0);
	lv_obj_add_style(item,&s->state_layer,LV_STATE_PRESSED);
	lv_obj_add_style(item,&s->drawer_item_selected,LV_STATE_CHECKED);
	lv_obj_add_style(item,&s->focus_ring,LV_STATE_FOCUS_KEY);
	lv_obj_set_width(item,LV_PCT(100));
	lv_obj_set_flex_flow(item,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(item,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(item,LV_OBJ_FLAG_SCROLLABLE);
	aux_m3_focusable(item);
	if(icon)(void)aux_m3_text(item,AUX_M3_TEXT_TITLE,icon);
	text=aux_m3_text(item,AUX_M3_TEXT_LABEL,label);
	lv_label_set_long_mode(text,LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(text,1);
	return item;
}

void aux_m3_nav_drawer_select(lv_obj_t*drawer,lv_obj_t*item){
	uint32_t count=drawer?lv_obj_get_child_count(drawer):0;
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*child=lv_obj_get_child(drawer,(int32_t)index);
		if(child==item)lv_obj_add_state(child,LV_STATE_CHECKED);
		else lv_obj_remove_state(child,LV_STATE_CHECKED);
	}
}

lv_obj_t*aux_m3_tabs(lv_obj_t*parent){
	lv_obj_t*tabs=lv_tabview_create(parent);
	lv_tabview_set_tab_bar_size(tabs,aux_m3_dp(48));
	lv_obj_set_width(tabs,LV_PCT(100));
	lv_obj_set_flex_grow(tabs,1);
	return tabs;
}

lv_obj_t*aux_m3_dialog(lv_obj_t*parent,const char*title,const char*text){
	lv_obj_t*dialog=lv_msgbox_create(parent);
	lv_obj_t*label;
	lv_obj_set_width(dialog,LV_MIN(aux_m3_dp(400),lv_pct(90)));
	if(title){
		label=lv_msgbox_add_title(dialog,title);
		aux_m3_text_set_role(label,AUX_M3_TEXT_TITLE);
		lv_obj_set_height(lv_msgbox_get_header(dialog),LV_SIZE_CONTENT);
	}
	if(text){
		label=lv_msgbox_add_text(dialog,text);
		aux_m3_text_set_role(label,AUX_M3_TEXT_BODY_SMALL);
	}
	return dialog;
}

lv_obj_t*aux_m3_dialog_action(lv_obj_t*dialog,const char*label){
	lv_obj_t*footer;
	lv_obj_t*button=dialog?lv_msgbox_add_footer_button(dialog,label):NULL;
	if(!button)return NULL;
	footer=lv_msgbox_get_footer(dialog);
	if(footer){
		lv_obj_set_flex_align(footer,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(footer,aux_m3_dp(8),0);
		lv_obj_set_height(footer,LV_SIZE_CONTENT);
	}
	lv_obj_set_size(button,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
	return button;
}

void aux_m3_dialog_close(lv_obj_t*dialog){
	if(dialog)lv_msgbox_close(dialog);
}
