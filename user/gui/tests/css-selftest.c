/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/css.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<gui/theme-pack.h>
#include<errno.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define TEST_WIDTH 160
#define TEST_HEIGHT 80

static uint32_t pixels[TEST_WIDTH*TEST_HEIGHT];
static unsigned failures,checks;

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void flush_display(lv_display_t*display,const lv_area_t*area,uint8_t*map){
	(void)area;(void)map;
	lv_display_flush_ready(display);
}

static aux_css_sheet*parse_css(const char*text,const char*path){
	aux_css_diag diag;
	aux_css_sheet*sheet=aux_css_parse(text,strlen(text),path,&diag);
	if(!sheet)printf("css: %s:%u:%u: %s\n",path,diag.line,diag.column,diag.message);
	return sheet;
}

static lv_color_t style_color(lv_obj_t*obj,lv_part_t part,lv_style_prop_t prop){
	return lv_obj_get_style_prop(obj,part,prop).color;
}

static bool color_is(lv_color_t color,uint8_t red,uint8_t green,uint8_t blue){
	return color.red==red&&color.green==green&&color.blue==blue;
}

static uint32_t pixel(unsigned x,unsigned y){
	return pixels[y*TEST_WIDTH+x]&0xffffffU;
}

static void test_cascade(lv_obj_t*root){
	static const char css[]=
		":root{--accent:#336699;}\n"
		"lv_button{background-color:#111111;radius:2px;}\n"
		".card{background-color:#222222;color:#eeeeee;}\n"
		"#hero{background-color:var(--accent);}\n"
		"lv_button.card{background-color:#444444;}\n"
		".card{background-color:#555555;}\n";
	aux_css_sheet*sheet=parse_css(css,"<cascade.css>");
	lv_obj_t*button=lv_button_create(root);
	lv_color_t color;
	uint32_t before;
	check(sheet!=NULL,"the cascade sheet parses");
	if(!sheet)return;
	check(aux_css_set_name(button,"hero")==0&&aux_css_set_class(button,"card")==0,
		"an object takes a CSS name and classes");
	before=lv_obj_get_style_count(button);
	check(aux_css_apply(sheet,root)==0,"the cascade sheet applies to a tree");
	color=style_color(button,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0x33,0x66,0x99),"an id selector outranks type, class and source order");
	check(lv_obj_get_style_count(button)==before+1,"matching rules merge into one base style");
	(void)aux_css_set_name(button,"");
	check(aux_css_apply_object(sheet,button)==0,"a name change recomputes one object");
	color=style_color(button,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0x44,0x44,0x44),"a type plus class selector outranks a class alone");
	(void)aux_css_set_class(button,"");
	check(aux_css_apply_object(sheet,button)==0,"a class change recomputes one object");
	color=style_color(button,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0x11,0x11,0x11),"the remaining type selector still applies");
	aux_css_free(sheet);
}

static void test_states(lv_obj_t*root){
	static const char css[]=
		".pressed{background-color:#202020;}\n"
		".pressed:pressed{background-color:#ff0000;}\n"
		".pressed:pressed:focused{background-color:#00ff00;}\n"
		".focus:focused{outline-width:3px;outline-color:#00ffff;}\n";
	aux_css_sheet*sheet=parse_css(css,"<states.css>");
	lv_obj_t*pressed=lv_obj_create(root),*focus=lv_obj_create(root);
	lv_color_t color;
	int32_t width;
	uint32_t baseline;
	check(sheet!=NULL,"the state sheet parses");
	if(!sheet)return;
	(void)aux_css_set_class(pressed,"pressed");
	(void)aux_css_set_class(focus,"focus");
	baseline=lv_obj_get_style_count(focus);
	check(aux_css_apply(sheet,root)==0,"the state sheet applies");
	color=style_color(pressed,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0x20,0x20,0x20),"the base state paints the base style");
	lv_obj_add_state(pressed,LV_STATE_PRESSED);
	color=style_color(pressed,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0xff,0,0),"a pressed overlay wins while pressed");
	lv_obj_remove_state(pressed,LV_STATE_PRESSED);
	color=style_color(pressed,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0x20,0x20,0x20),"the base style returns after the state clears");
	lv_obj_add_state(pressed,LV_STATE_PRESSED|LV_STATE_FOCUS_KEY);
	color=style_color(pressed,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0,0xff,0),"a combined state selector matches both exact bits");
	lv_obj_remove_state(pressed,LV_STATE_PRESSED);
	color=style_color(pressed,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0x20,0x20,0x20),"keyboard focus alone does not match a pressed overlay");
	lv_obj_remove_state(pressed,LV_STATE_FOCUS_KEY);
	lv_obj_add_state(focus,LV_STATE_FOCUSED);
	width=lv_obj_get_style_prop(focus,LV_PART_MAIN,LV_STYLE_OUTLINE_WIDTH).num;
	check(width>0,"focused maps to LV_STATE_FOCUSED");
	lv_obj_remove_state(focus,LV_STATE_FOCUSED);
	lv_obj_add_state(focus,LV_STATE_FOCUS_KEY);
	width=lv_obj_get_style_prop(focus,LV_PART_MAIN,LV_STYLE_OUTLINE_WIDTH).num;
	check(width>0,"focused maps to the keyboard focus state too");
	color=style_color(focus,LV_PART_MAIN,LV_STYLE_OUTLINE_COLOR);
	check(color_is(color,0,0xff,0xff),"focus state carries its overlay properties");
	lv_obj_add_state(focus,LV_STATE_FOCUSED);
	width=lv_obj_get_style_prop(focus,LV_PART_MAIN,LV_STYLE_OUTLINE_WIDTH).num;
	check(width>0&&lv_obj_get_style_count(focus)==baseline+2,
		"both focus states can be active through the two exact selectors");
	lv_obj_remove_state(focus,LV_STATE_FOCUSED|LV_STATE_FOCUS_KEY);
	aux_css_free(sheet);
}

static void test_style_values(lv_obj_t*root){
	static const char css[]=
		".transform{transform-scale:1.5;transform-rotation:1rad;}\n"
		".step-start{transition:background-color 1s step-start;}\n"
		".step-end{transition:background-color 1s step-end;}\n"
		".family{font-family:mono;}\n"
		".sized{font-family:sans;font-size:22px;}\n";
	static lv_style_t font_base;
	aux_css_sheet*sheet=parse_css(css,"<style-values.css>");
	lv_obj_t*transform=lv_obj_create(root),*start=lv_obj_create(root);
	lv_obj_t*end=lv_obj_create(root),*family=lv_obj_create(root),*sized=lv_obj_create(root);
	const lv_style_transition_dsc_t*transition;
	lv_anim_t anim={.start_value=0,.end_value=100,.duration=100,.act_time=0};
	lv_style_value_t value;
	const lv_font_t*original;
	check(sheet!=NULL,"the style-value sheet parses");
	if(!sheet)return;
	(void)aux_css_set_class(transform,"transform");
	(void)aux_css_set_class(start,"step-start");
	(void)aux_css_set_class(end,"step-end");
	(void)aux_css_set_class(family,"family");
	(void)aux_css_set_class(sized,"sized");
	original=aux_lv_font_px(22);
	lv_style_init(&font_base);
	lv_style_set_text_font(&font_base,original);
	lv_obj_add_style(family,&font_base,0);
	check(aux_css_apply_object(sheet,transform)==0&&
		lv_obj_get_style_prop(transform,LV_PART_MAIN,LV_STYLE_TRANSFORM_SCALE_X).num==384&&
		lv_obj_get_style_prop(transform,LV_PART_MAIN,LV_STYLE_TRANSFORM_ROTATION).num>571,
		"decimal scale and radian rotation reach LVGL in their native units");
	check(aux_css_apply_object(sheet,start)==0&&aux_css_apply_object(sheet,end)==0,
		"step transition rules apply");
	value=lv_obj_get_style_prop(start,LV_PART_MAIN,LV_STYLE_TRANSITION);
	transition=value.ptr;
	check(transition&&transition->path_xcb&&transition->path_xcb(&anim)==100,
		"step-start reaches its end value at the start of the transition");
	value=lv_obj_get_style_prop(end,LV_PART_MAIN,LV_STYLE_TRANSITION);
	transition=value.ptr;
	check(transition&&transition->path_xcb&&transition->path_xcb(&anim)==0,
		"step-end keeps its start value at the start of the transition");
	check(aux_css_apply_object(sheet,family)==0&&
		lv_obj_get_style_text_font(family,0)==aux_lv_font_mono_px(22),
		"font-family alone keeps the object's base font size");
	check(aux_css_apply_object(sheet,sized)==0&&
		lv_obj_get_style_text_font(sized,0)==original,
		"font-family and font-size still select the requested face and size");
	aux_css_free(sheet);
}

static void test_tree_depth(lv_obj_t*root){
	static const char css[]=".deep{color:#ff0000;}\n";
	aux_css_sheet*sheet=parse_css(css,"<deep.css>");
	lv_obj_t*anchor=lv_obj_create(root),*node=anchor;
	for(unsigned depth=0;depth<AUX_CSS_TREE_DEPTH_MAX;depth++)node=lv_obj_create(node);
	(void)aux_css_set_class(node,"deep");
	errno=0;
	check(sheet&&aux_css_apply(sheet,root)<0&&errno==E2BIG,
		"an object tree deeper than the apply limit fails instead of exhausting the stack");
	aux_css_free(sheet);
	lv_obj_delete(anchor);
}

static void test_theme_sync(void){
	shell_prefs stored,current;
	shell_prefs_init(&stored);
	snprintf(stored.theme_pack,sizeof(stored.theme_pack),"%s","ocean");
	current=stored;
	current.theme=SHELL_PREFS_THEME_LIGHT;
	check(shell_prefs_theme_sync(&stored,&current)&&stored.theme==SHELL_PREFS_THEME_LIGHT&&
		!strcmp(stored.theme_pack,"ocean"),
		"a legacy theme change keeps an explicitly selected custom pack");
	shell_prefs_init(&stored);
	current=stored;
	current.theme=SHELL_PREFS_THEME_LIGHT;
	check(shell_prefs_theme_sync(&stored,&current)&&
		!strcmp(stored.theme_pack,"material3-light"),
		"a legacy theme change follows the matching built-in default pack");
	current=stored;
	check(!shell_prefs_theme_sync(&stored,&current),
		"an unchanged theme does not request a rebuild");
}

static void test_descendants_and_cleanup(lv_obj_t*root){
	static const char css[]=
		".parent label{color:#00ff00;}\n"
		".replace{background-color:#ff0000;}\n";
	static const char replacement[]=".replace{background-color:#00ff00;}\n";
	aux_css_sheet*sheet=parse_css(css,"<descendant.css>");
	aux_css_sheet*next=parse_css(replacement,"<replacement.css>");
	lv_obj_t*parent=lv_obj_create(root),*label=lv_label_create(parent),*replace=lv_obj_create(root);
	lv_color_t color;
	uint32_t baseline=lv_obj_get_style_count(replace);
	check(sheet&&next,"the descendant and replacement sheets parse");
	if(!sheet||!next){aux_css_free(sheet);aux_css_free(next);return;}
	(void)aux_css_set_class(parent,"parent");
	(void)aux_css_set_class(replace,"replace");
	check(aux_css_apply(sheet,parent)==0,"a subtree applies its own sheet");
	color=style_color(label,LV_PART_MAIN,LV_STYLE_TEXT_COLOR);
	check(color_is(color,0,0xff,0),"a descendant selector reaches a child object");
	check(aux_css_apply_object(sheet,replace)==0,"the replace object takes its first sheet");
	color=style_color(replace,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0xff,0,0),"the first replacement colour applies");
	check(aux_css_apply_object(next,replace)==0,"a second sheet replaces the first");
	color=style_color(replace,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color_is(color,0,0xff,0)&&
		lv_obj_get_style_count(replace)==baseline+1,
		"replacing a sheet removes the old style before adding the new one");
	aux_css_clear(root);
	check(lv_obj_get_style_count(replace)==baseline,
		"clearing CSS removes exactly the styles that CSS added");
	lv_obj_delete(replace);
	lv_obj_delete(parent);
	aux_css_free(sheet);
	aux_css_free(next);
}

static int32_t style_num(lv_obj_t*obj,lv_style_prop_t prop){
	return lv_obj_get_style_prop(obj,LV_PART_MAIN,prop).num;
}

/* A length of none removes what the theme put there, and words reach LVGL as well as numbers. */
static void test_values(lv_obj_t*root){
	static const char css[]=
		".flat{border-width:0;radius:0px;padding-left:0;padding-top:1px;}\n"
		".words{text-align:right;text-decoration:underline;border-side:top left;}\n";
	aux_css_sheet*sheet=parse_css(css,"<values.css>");
	lv_obj_t*flat=lv_obj_create(root),*words=lv_label_create(root);
	check(sheet!=NULL,"the value sheet parses");
	if(!sheet)return;
	(void)aux_css_set_class(flat,"flat");
	(void)aux_css_set_class(words,"words");
	check(aux_css_apply(sheet,root)==0,"the value sheet applies");
	check(style_num(flat,LV_STYLE_BORDER_WIDTH)==0&&style_num(flat,LV_STYLE_RADIUS)==0&&
		style_num(flat,LV_STYLE_PAD_LEFT)==0,"a length of zero is no length at all");
	check(style_num(flat,LV_STYLE_PAD_TOP)>=1,"a length of one pixel stays visible");
	check(style_num(words,LV_STYLE_TEXT_ALIGN)==LV_TEXT_ALIGN_RIGHT,"text-align reaches the text");
	check(style_num(words,LV_STYLE_TEXT_DECOR)==LV_TEXT_DECOR_UNDERLINE,
		"text-decoration reaches the text");
	check(style_num(words,LV_STYLE_BORDER_SIDE)==(LV_BORDER_SIDE_TOP|LV_BORDER_SIDE_LEFT),
		"border-side reaches the border");
	aux_css_clear(root);
	lv_obj_delete(flat);
	lv_obj_delete(words);
	aux_css_free(sheet);
}

/* A theme's rules reach every object, below what the application's own sheet says. */
static void test_base(lv_obj_t*root){
	static const char theme[]=
		"#own{background-color:#ff0000;color:#00ff00;}\n"
		"lv_label{color:#0000ff;}\n";
	static const char css[]=
		".own{background-color:#123456;}\n"
		".own.late{background-color:#654321;}\n";
	aux_css_sheet*base=parse_css(theme,"<theme.css>"),*sheet=parse_css(css,"<own.css>");
	lv_obj_t*own=lv_obj_create(root),*label=lv_label_create(root);
	uint32_t own_count=lv_obj_get_style_count(own),label_count=lv_obj_get_style_count(label);
	check(base&&sheet,"the theme and application sheets parse");
	if(!base||!sheet){aux_css_free(base);aux_css_free(sheet);return;}
	(void)aux_css_set_name(own,"own");
	(void)aux_css_set_class(own,"own");
	aux_css_set_base(base);
	check(aux_css_apply(sheet,own)==0&&aux_css_apply_base(root)==0,"a sheet applies over a base");
	check(color_is(style_color(own,LV_PART_MAIN,LV_STYLE_BG_COLOR),0x12,0x34,0x56),
		"a class of the sheet outranks an id of the base");
	check(color_is(style_color(own,LV_PART_MAIN,LV_STYLE_TEXT_COLOR),0,0xff,0),
		"the base shows where the sheet says nothing");
	check(color_is(style_color(label,LV_PART_MAIN,LV_STYLE_TEXT_COLOR),0,0,0xff),
		"an object without a sheet takes the base");
	(void)aux_css_add_class(own,"late");
	check(aux_css_apply_object(sheet,own)==0&&
		color_is(style_color(own,LV_PART_MAIN,LV_STYLE_BG_COLOR),0x65,0x43,0x21)&&
		color_is(style_color(own,LV_PART_MAIN,LV_STYLE_TEXT_COLOR),0,0xff,0),
		"a later class change keeps the base below");
	aux_css_set_base(NULL);
	aux_css_clear(root);
	check(lv_obj_get_style_count(own)==own_count&&lv_obj_get_style_count(label)==label_count&&
		aux_css_apply_base(root)==0&&lv_obj_get_style_count(label)==label_count,
		"clearing CSS removes the base too, and none is put back");
	lv_obj_delete(own);
	lv_obj_delete(label);
	aux_css_free(sheet);
	aux_css_free(base);
}

static void test_many_rules(lv_obj_t*root){
	enum{RULE_COUNT=2000};
	size_t capacity=(size_t)RULE_COUNT*48U+1U,used=0;
	char*text=malloc(capacity);
	if(!text){check(false,"the many-rule corpus allocates");return;}
	for(unsigned index=0;index<RULE_COUNT;index++)
		used+=(size_t)snprintf(
			text+used,capacity-used,".wide{background-color:#%06x;}\n",index+1U
		);
	aux_css_sheet*sheet=parse_css(text,"<many.css>");
	lv_obj_t*obj=lv_obj_create(root);
	lv_color_t color;
	uint32_t baseline;
	free(text);
	check(sheet!=NULL,"two thousand matching rules parse");
	if(!sheet)return;
	(void)aux_css_set_class(obj,"wide");
	baseline=lv_obj_get_style_count(obj);
	check(aux_css_apply_object(sheet,obj)==0,"many matching rules apply");
	color=style_color(obj,LV_PART_MAIN,LV_STYLE_BG_COLOR);
	check(color.red==((RULE_COUNT>>16)&0xff)&&
		color.green==((RULE_COUNT>>8)&0xff)&&color.blue==(RULE_COUNT&0xff),
		"the last equal-specificity rule wins");
	check(lv_obj_get_style_count(obj)==baseline+1,
		"two thousand rules still produce one LVGL style");
	lv_obj_delete(obj);
	aux_css_free(sheet);
}

static void test_style_cap(lv_obj_t*root){
	static const char*states[16]={
		"",":pressed",":checked",":pressed:checked",":focused",
		":pressed:focused",":checked:focused",":pressed:checked:focused",
		":disabled",":pressed:disabled",":checked:disabled",":pressed:checked:disabled",
		":focused:disabled",":pressed:focused:disabled",":checked:focused:disabled",
		":pressed:checked:focused:disabled",
	};
	static const char*parts[8]={
		"main","indicator","knob","scrollbar","selected","cursor","items","placeholder",
	};
	char*text=malloc(16384U);
	size_t used=0;
	if(!text){check(false,"the style-cap corpus allocates");return;}
	for(unsigned part=0;part<8;part++)
		for(unsigned state=1;state<16;state++)
			used+=(size_t)snprintf(
				text+used,16384U-used,".cap%s::%s{background-color:#010101;}\n",
				states[state],parts[part]
			);
	aux_css_sheet*sheet=parse_css(text,"<cap.css>");
	lv_obj_t*obj=lv_obj_create(root);
	uint32_t baseline;
	free(text);
	check(sheet!=NULL,"the style-cap sheet parses");
	if(!sheet)return;
	(void)aux_css_set_class(obj,"cap");
	baseline=lv_obj_get_style_count(obj);
	errno=0;
	check(aux_css_apply_object(sheet,obj)<0&&errno==E2BIG,
		"more than twenty-four CSS styles on one object fail with E2BIG");
	check(lv_obj_get_style_count(obj)==baseline,
		"a failed style installation leaves no partial styles behind");
	lv_obj_delete(obj);
	aux_css_free(sheet);
}

static void test_render(lv_display_t*display,lv_obj_t*root){
	static const char css[]=
		".paint{background-color:#ff8000;background-opacity:100%;"
		"radius:0px;border-width:0px;}\n";
	aux_css_sheet*sheet=parse_css(css,"<paint.css>");
	lv_obj_t*paint;
	check(sheet!=NULL,"the paint sheet parses");
	if(!sheet)return;
	lv_obj_clean(root);
	paint=lv_obj_create(root);
	lv_obj_set_style_bg_color(root,lv_color_make(0,0,0),0);
	lv_obj_set_style_bg_opa(root,LV_OPA_COVER,0);
	lv_obj_set_pos(paint,10,10);
	lv_obj_set_size(paint,40,20);
	(void)aux_css_set_class(paint,"paint");
	check(aux_css_apply(sheet,root)==0,"the paint sheet applies");
	lv_refr_now(display);
	check(pixel(30,20)==0xff8000U,"the rendered pixel carries the CSS background");
	aux_css_clear(root);
	lv_refr_now(display);
	check(pixel(30,20)!=0xff8000U,"clearing CSS returns the rendered pixels");
	lv_obj_delete(paint);
	aux_css_free(sheet);
}

static void test_theme_pack(void){
	aux_theme_pack*pack=aux_theme_pack_load("material3-dark");
	gui_theme theme;
	check(pack&&!strcmp(aux_theme_pack_id(pack),"material3-dark")&&
		aux_theme_pack_token(pack,"md-sys-color-primary"),
		"the built-in dark pack exposes Material tokens");
	if(pack){
		gui_theme_select(&theme,SHELL_PREFS_THEME_DARK);
		check(aux_theme_pack_gui_theme(pack,&theme)==0&&
			!strcmp(theme.pack,"material3-dark"),
			"a built-in pack maps onto the shell palette");
		aux_theme_pack_release(pack);
	}
}

int main(void){
	lv_display_t*display;
	lv_obj_t*root;
	lv_init();
	display=lv_display_create(TEST_WIDTH,TEST_HEIGHT);
	check(display!=NULL,"a software display is created");
	if(!display)return 1;
	lv_display_set_color_format(display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(display,flush_display);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
	root=lv_display_get_screen_active(display);
	test_cascade(root);
	test_states(root);
	test_style_values(root);
	test_descendants_and_cleanup(root);
	test_values(root);
	test_base(root);
	test_tree_depth(root);
	test_many_rules(root);
	test_style_cap(root);
	test_render(display,root);
	test_theme_pack();
	test_theme_sync();
	lv_display_delete(display);
	lv_deinit();
	printf("gui-css-selftest: %u passed, %u failed\n",checks-failures,failures);
	return failures?1:0;
}
