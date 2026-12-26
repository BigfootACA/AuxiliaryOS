/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"css-private.h"
#include<core/lv_obj_class_private.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<ctype.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define CSS_OBJECT_STYLE_MAX 24U
#define CSS_IDENT_MAX 64U
#define CSS_CLASSES_MAX 512U

typedef struct css_owned_style{
	lv_style_t style;
	lv_style_transition_dsc_t transition;
	lv_style_prop_t transition_props[AUX_CSS_MAX_TRANSITIONS+1U];
	bool has_transition;
}css_owned_style;

typedef struct css_obj_meta{
	lv_obj_t*obj;
	struct css_obj_meta*next;
	char*name;
	char*classes;
	css_owned_style**styles;
	size_t style_count,style_capacity;
}css_obj_meta;

typedef struct css_style_spec{
	css_decl*winner[CSS_PROP_COUNT];
	lv_part_t part;
	css_owned_style*owned;
	uint8_t states;
	unsigned properties,selectors;
}css_style_spec;

/* Above any selector's own specificity, so that a sheet wins over the base below it. */
#define CSS_SPECIFICITY_SHEET (1<<30)
enum{CSS_LAYER_BASE,CSS_LAYER_SHEET,CSS_LAYER_COUNT};

static css_obj_meta*css_metas;
static const aux_css_sheet*css_base;

static css_obj_meta*css_meta_find(const lv_obj_t*obj){
	for(css_obj_meta*meta=css_metas;meta;meta=meta->next)
		if(meta->obj==obj)return meta;
	return NULL;
}

static void css_meta_styles_clear(css_obj_meta*meta){
	if(!meta)return;
	for(size_t index=0;index<meta->style_count;index++){
		css_owned_style*owned=meta->styles[index];
		lv_obj_remove_style(meta->obj,&owned->style,LV_PART_ANY|LV_STATE_ANY);
		lv_style_reset(&owned->style);
		free(owned);
	}
	meta->style_count=0;
}

static void css_meta_free(css_obj_meta*meta){
	css_obj_meta**link=&css_metas;
	if(!meta)return;
	css_meta_styles_clear(meta);
	while(*link&&*link!=meta)link=&(*link)->next;
	if(*link)*link=meta->next;
	free(meta->styles);
	free(meta->name);
	free(meta->classes);
	free(meta);
}

static void css_obj_deleted(lv_event_t*event){
	css_meta_free(css_meta_find(lv_event_get_target(event)));
}

static css_obj_meta*css_meta_get(const lv_obj_t*obj,bool create){
	css_obj_meta*meta=css_meta_find(obj);
	if(meta||!create||!obj)return meta;
	if(!(meta=calloc(1,sizeof(*meta))))return NULL;
	meta->obj=(lv_obj_t*)obj;
	meta->next=css_metas;
	css_metas=meta;
	lv_obj_add_event_cb((lv_obj_t*)obj,css_obj_deleted,LV_EVENT_DELETE,NULL);
	return meta;
}

static int css_meta_style_add(css_obj_meta*meta,css_owned_style*owned){
	if(meta->style_count==meta->style_capacity){
		size_t capacity=meta->style_capacity?meta->style_capacity*2U:4U;
		css_owned_style**next=realloc(meta->styles,capacity*sizeof(*next));
		if(!next){errno=ENOMEM;return -1;}
		meta->styles=next;meta->style_capacity=capacity;
	}
	meta->styles[meta->style_count++]=owned;
	return 0;
}

static bool css_ident_char(char c){
	return isalnum((unsigned char)c)||c=='_'||c=='-';
}

static int css_ident_copy(const char*text,char**result){
	char*out;
	size_t length;
	if(!text||!result){errno=EINVAL;return -1;}
	length=strlen(text);
	if(length>=CSS_IDENT_MAX){errno=ENAMETOOLONG;return -1;}
	for(size_t index=0;index<length;index++)
		if(!css_ident_char(text[index])){errno=EINVAL;return -1;}
	if(!length){free(*result);*result=NULL;return 0;}
	if(!(out=strdup(text)))return -1;
	free(*result);
	*result=out;
	return 0;
}

static int css_classes_normalize(const char*text,char**result){
	char out[CSS_CLASSES_MAX],*at=out;
	const char*p=text?text:"";
	if(!result){errno=EINVAL;return -1;}
	while(*p){
		while(*p&&isspace((unsigned char)*p))p++;
		if(!*p)break;
		const char*start=p;
		while(*p&&!isspace((unsigned char)*p)){
			if(!css_ident_char(*p)){errno=EINVAL;return -1;}
			p++;
		}
		size_t length=(size_t)(p-start);
		if(at!=out)*at++=' ';
		if((size_t)(at-out)+length>=sizeof(out)){errno=E2BIG;return -1;}
		memcpy(at,start,length);at+=length;
	}
	*at=0;
	if(at==out){
		free(*result);*result=NULL;
		return 0;
	}
	char*copy=strdup(out);
	if(!copy)return -1;
	free(*result);*result=copy;
	return 0;
}

static bool css_has_class(const char*classes,const char*name){
	size_t length=strlen(name);
	const char*at=classes;
	if(!classes)return false;
	while(*at){
		const char*end=strchr(at,' ');
		size_t part=end?(size_t)(end-at):strlen(at);
		if(part==length&&!memcmp(at,name,length))return true;
		if(!end)break;
		at=end+1;
	}
	return false;
}

int aux_css_set_name(lv_obj_t*obj,const char*name){
	css_obj_meta*meta;
	if(!obj||!name){errno=EINVAL;return -1;}
	if(!(meta=css_meta_get(obj,true)))return -1;
	return css_ident_copy(name,&meta->name);
}

const char*aux_css_get_name(const lv_obj_t*obj){
	css_obj_meta*meta=css_meta_find(obj);
	return meta&&meta->name?meta->name:"";
}

int aux_css_set_class(lv_obj_t*obj,const char*classes){
	css_obj_meta*meta;
	if(!obj||!classes){errno=EINVAL;return -1;}
	if(!(meta=css_meta_get(obj,true)))return -1;
	return css_classes_normalize(classes,&meta->classes);
}

const char*aux_css_get_class(const lv_obj_t*obj){
	css_obj_meta*meta=css_meta_find(obj);
	return meta&&meta->classes?meta->classes:"";
}

int aux_css_add_class(lv_obj_t*obj,const char*name){
	css_obj_meta*meta;
	char classes[CSS_CLASSES_MAX];
	int length;
	if(!obj||!name||!name[0]){errno=EINVAL;return -1;}
	if(!(meta=css_meta_get(obj,true)))return -1;
	if(css_has_class(meta->classes,name))return 0;
	length=meta->classes?snprintf(classes,sizeof(classes),"%s %s",meta->classes,name):
		snprintf(classes,sizeof(classes),"%s",name);
	if(length<0||(size_t)length>=sizeof(classes)){errno=EOVERFLOW;return -1;}
	return css_classes_normalize(classes,&meta->classes);
}

int aux_css_remove_class(lv_obj_t*obj,const char*name){
	css_obj_meta*meta=css_meta_find(obj);
	char out[CSS_CLASSES_MAX],*at=out;
	const char*p;
	size_t length;
	if(!obj||!name||!name[0]){errno=EINVAL;return -1;}
	if(!meta||!meta->classes)return 0;
	length=strlen(name);p=meta->classes;
	while(*p){
		const char*end=strchr(p,' ');
		size_t part=end?(size_t)(end-p):strlen(p);
		if(part!=length||memcmp(p,name,length)){
			if(at!=out)*at++=' ';
			if((size_t)(at-out)+part>=sizeof(out)){errno=E2BIG;return -1;}
			memcpy(at,p,part);at+=part;
		}
		if(!end)break;
		p=end+1;
	}
	*at=0;
	return css_classes_normalize(out,&meta->classes);
}

static bool css_type_alias(const char*name,const char*selector){
#define CSS_TYPE(name) {name,name},{"lv_" name,name}
#define CSS_TYPE_XML(xml,name) {xml,name}
	static const struct{const char*name,*alias;}aliases[]={
		CSS_TYPE_XML("lv_animimage","animimg"),
		CSS_TYPE_XML("lv_button","btn"),
		CSS_TYPE_XML("lv_buttonmatrix","btnmatrix"),
		CSS_TYPE_XML("lv_list_button","list-btn"),
		CSS_TYPE_XML("lv_list_text","list-text"),
		CSS_TYPE("arc"),CSS_TYPE("bar"),CSS_TYPE("btn"),CSS_TYPE("btnmatrix"),
		CSS_TYPE("calendar"),CSS_TYPE("calendar-header-arrow"),
		CSS_TYPE("calendar-header-dropdown"),CSS_TYPE("canvas"),CSS_TYPE("chart"),
		CSS_TYPE("checkbox"),CSS_TYPE("dropdown"),CSS_TYPE("dropdown-list"),
		CSS_TYPE("image"),CSS_TYPE("imagebutton"),CSS_TYPE("keyboard"),CSS_TYPE("label"),
		CSS_TYPE("led"),CSS_TYPE("line"),CSS_TYPE("list"),CSS_TYPE("list-btn"),
		CSS_TYPE("list-text"),CSS_TYPE("lottie"),CSS_TYPE("menu"),CSS_TYPE("menu-cont"),
		CSS_TYPE("menu-page"),CSS_TYPE("menu-section"),CSS_TYPE("menu-separator"),
		CSS_TYPE("msgbox"),CSS_TYPE("msgbox-backdrop"),CSS_TYPE("msgbox-content"),
		CSS_TYPE("msgbox-footer"),CSS_TYPE("msgbox-footer-button"),CSS_TYPE("msgbox-header"),
		CSS_TYPE("msgbox-header-button"),CSS_TYPE("obj"),CSS_TYPE("roller"),
		CSS_TYPE("roller-label"),
		CSS_TYPE("scale"),CSS_TYPE("slider"),CSS_TYPE("span"),CSS_TYPE("spinbox"),
		CSS_TYPE("spinner"),CSS_TYPE("switch"),CSS_TYPE("table"),CSS_TYPE("tabview"),
		CSS_TYPE("templ"),CSS_TYPE("textarea"),CSS_TYPE("tile"),CSS_TYPE("tileview"),
		CSS_TYPE("win"),CSS_TYPE("animimg"),
	};
	for(size_t index=0;index<sizeof(aliases)/sizeof(aliases[0]);index++)
		if((!strcmp(name,aliases[index].name)&&!strcmp(selector,aliases[index].alias))||
			(!strcmp(name,aliases[index].alias)&&!strcmp(selector,aliases[index].name)))
			return true;
	return false;
#undef CSS_TYPE
#undef CSS_TYPE_XML
}

static bool css_type_equal(const char*name,const char*selector){
	return !strcmp(name,selector)||css_type_alias(name,selector);
}

static bool css_compound_match(const css_compound*compound,const lv_obj_t*obj){
	const char*name;
	css_obj_meta*meta;
	if(!compound||!obj)return false;
	if(compound->universal)return true;
	if(compound->type[0]){
		const lv_obj_class_t*class_p=lv_obj_get_class(obj);
		name=class_p?class_p->name:NULL;
		if(!name||!css_type_equal(name,compound->type))return false;
	}
	meta=css_meta_find(obj);
	if(compound->id[0]&&(!meta||!meta->name||strcmp(meta->name,compound->id)))return false;
	for(unsigned index=0;index<compound->class_count;index++)
		if(!meta||!css_has_class(meta->classes,compound->classes[index]))return false;
	return true;
}

static bool css_selector_match(const css_selector*selector,unsigned index,const lv_obj_t*obj){
	if(!css_compound_match(&selector->compounds[index],obj))return false;
	if(!index)return true;
	for(const lv_obj_t*parent=lv_obj_get_parent(obj);parent;parent=lv_obj_get_parent(parent))
		if(css_selector_match(selector,index-1,parent))return true;
	return false;
}

static int css_specificity(const css_selector*selector){
	return (int)selector->ids<<20|(int)selector->classes<<10|selector->types;
}

static lv_part_t css_part(const css_compound*compound){
	switch(compound->part?compound->part-1:0){
	case CSS_PART_INDICATOR:return LV_PART_INDICATOR;
	case CSS_PART_KNOB:return LV_PART_KNOB;
	case CSS_PART_SCROLLBAR:return LV_PART_SCROLLBAR;
	case CSS_PART_SELECTED:return LV_PART_SELECTED;
	case CSS_PART_CURSOR:return LV_PART_CURSOR;
	case CSS_PART_ITEMS:return LV_PART_ITEMS;
	case CSS_PART_PLACEHOLDER:return LV_PART_TEXTAREA_PLACEHOLDER;
	default:return LV_PART_MAIN;
	}
}

static bool css_decl_better(
	const css_decl*decl,int specificity,const css_decl*current,int current_specificity
){
	return !current||specificity>current_specificity||
		(specificity==current_specificity&&decl->order>current->order);
}

static unsigned css_compute_sheet(
	const aux_css_sheet*sheet,const lv_obj_t*obj,lv_part_t part,uint8_t states,
	int layer,css_decl*winner[CSS_PROP_COUNT],int specificity[CSS_PROP_COUNT]
){
	unsigned count=0;
	for(size_t rule_index=0;rule_index<sheet->rule_count;rule_index++){
		const css_rule*rule=&sheet->rules[rule_index];
		for(unsigned selector_index=0;selector_index<rule->selector_count;selector_index++){
			const css_selector*selector=&rule->selectors[selector_index];
			const css_compound*right=&selector->compounds[selector->count-1];
			if((right->states&~states)||css_part(right)!=part)continue;
			if(!css_selector_match(selector,selector->count-1,obj))continue;
			int spec=css_specificity(selector)+layer;
			for(size_t decl_index=0;decl_index<rule->decl_count;decl_index++){
				css_decl*decl=&rule->decls[decl_index];
				if(decl->prop<=CSS_PROP_NONE||decl->prop>=CSS_PROP_COUNT)continue;
				if(css_decl_better(decl,spec,winner[decl->prop],specificity[decl->prop])){
					if(!winner[decl->prop])count++;
					winner[decl->prop]=decl;specificity[decl->prop]=spec;
				}
			}
		}
	}
	return count;
}

static unsigned css_compute(
	const aux_css_sheet*const layers[CSS_LAYER_COUNT],const lv_obj_t*obj,lv_part_t part,
	uint8_t states,css_decl*winner[CSS_PROP_COUNT]
){
	int specificity[CSS_PROP_COUNT]={0};
	unsigned count=0;
	memset(winner,0,CSS_PROP_COUNT*sizeof(*winner));
	for(int layer=0;layer<CSS_LAYER_COUNT;layer++)
		if(layers[layer])count+=css_compute_sheet(
			layers[layer],obj,part,states,layer*CSS_SPECIFICITY_SHEET,winner,specificity
		);
	return count;
}

static bool css_spec_same(const css_style_spec*first,const css_style_spec*second){
	if(first->part!=second->part||first->properties!=second->properties)return false;
	for(unsigned prop=0;prop<CSS_PROP_COUNT;prop++){
		const css_decl*a=first->winner[prop],*b=second->winner[prop];
		if(!a||!b){
			if(a!=b)return false;
		}else if(!css_value_equal(&a->value,&b->value))return false;
	}
	return true;
}

static bool css_spec_duplicate(
	const css_style_spec*specs,unsigned count,const css_style_spec*next
){
	for(unsigned index=0;index<count;index++)
		if((specs[index].states&~next->states)==0&&css_spec_same(&specs[index],next))
			return true;
	return false;
}

static int32_t css_rotation(int32_t deci_degrees){
	if(deci_degrees>32767)return 32767;
	if(deci_degrees< -32768)return -32768;
	return deci_degrees;
}

static int32_t css_size(const css_value*value){
	if(value->unit==CSS_UNIT_AUTO||value->unit==CSS_UNIT_CONTENT)return LV_SIZE_CONTENT;
	if(value->unit==CSS_UNIT_PCT)return LV_PCT(value->num);
	/* Scaling keeps a length at one pixel or more; none stays none. */
	if(!value->num)return 0;
	return (int32_t)shell_prefs_px((uint32_t)value->num);
}

static lv_style_prop_t css_lvgl_prop(css_prop prop){
	switch(prop){
	case CSS_PROP_BG_COLOR:return LV_STYLE_BG_COLOR;
	case CSS_PROP_BG_OPA:return LV_STYLE_BG_OPA;
	case CSS_PROP_TEXT_COLOR:return LV_STYLE_TEXT_COLOR;
	case CSS_PROP_OPA:return LV_STYLE_OPA;
	case CSS_PROP_TEXT_OPA:return LV_STYLE_TEXT_OPA;
	case CSS_PROP_TEXT_ALIGN:return LV_STYLE_TEXT_ALIGN;
	case CSS_PROP_TEXT_DECOR:return LV_STYLE_TEXT_DECOR;
	case CSS_PROP_LINE_HEIGHT:return LV_STYLE_TEXT_LINE_SPACE;
	case CSS_PROP_LETTER_SPACE:return LV_STYLE_TEXT_LETTER_SPACE;
	case CSS_PROP_WIDTH:return LV_STYLE_WIDTH;
	case CSS_PROP_HEIGHT:return LV_STYLE_HEIGHT;
	case CSS_PROP_MIN_WIDTH:return LV_STYLE_MIN_WIDTH;
	case CSS_PROP_MAX_WIDTH:return LV_STYLE_MAX_WIDTH;
	case CSS_PROP_MIN_HEIGHT:return LV_STYLE_MIN_HEIGHT;
	case CSS_PROP_MAX_HEIGHT:return LV_STYLE_MAX_HEIGHT;
	case CSS_PROP_PAD_TOP:return LV_STYLE_PAD_TOP;
	case CSS_PROP_PAD_BOTTOM:return LV_STYLE_PAD_BOTTOM;
	case CSS_PROP_PAD_LEFT:return LV_STYLE_PAD_LEFT;
	case CSS_PROP_PAD_RIGHT:return LV_STYLE_PAD_RIGHT;
	case CSS_PROP_PAD_ROW:return LV_STYLE_PAD_ROW;
	case CSS_PROP_PAD_COLUMN:return LV_STYLE_PAD_COLUMN;
	case CSS_PROP_MARGIN_TOP:return LV_STYLE_MARGIN_TOP;
	case CSS_PROP_MARGIN_BOTTOM:return LV_STYLE_MARGIN_BOTTOM;
	case CSS_PROP_MARGIN_LEFT:return LV_STYLE_MARGIN_LEFT;
	case CSS_PROP_MARGIN_RIGHT:return LV_STYLE_MARGIN_RIGHT;
	case CSS_PROP_RADIUS:return LV_STYLE_RADIUS;
	case CSS_PROP_BORDER_WIDTH:return LV_STYLE_BORDER_WIDTH;
	case CSS_PROP_BORDER_COLOR:return LV_STYLE_BORDER_COLOR;
	case CSS_PROP_BORDER_OPA:return LV_STYLE_BORDER_OPA;
	case CSS_PROP_BORDER_SIDE:return LV_STYLE_BORDER_SIDE;
	case CSS_PROP_OUTLINE_WIDTH:return LV_STYLE_OUTLINE_WIDTH;
	case CSS_PROP_OUTLINE_COLOR:return LV_STYLE_OUTLINE_COLOR;
	case CSS_PROP_OUTLINE_OPA:return LV_STYLE_OUTLINE_OPA;
	case CSS_PROP_OUTLINE_PAD:return LV_STYLE_OUTLINE_PAD;
	case CSS_PROP_SHADOW_WIDTH:return LV_STYLE_SHADOW_WIDTH;
	case CSS_PROP_SHADOW_COLOR:return LV_STYLE_SHADOW_COLOR;
	case CSS_PROP_SHADOW_OPA:return LV_STYLE_SHADOW_OPA;
	case CSS_PROP_SHADOW_OFFSET_X:return LV_STYLE_SHADOW_OFFSET_X;
	case CSS_PROP_SHADOW_OFFSET_Y:return LV_STYLE_SHADOW_OFFSET_Y;
	case CSS_PROP_SHADOW_SPREAD:return LV_STYLE_SHADOW_SPREAD;
	case CSS_PROP_TRANSFORM_SCALE:return LV_STYLE_TRANSFORM_SCALE_X;
	case CSS_PROP_TRANSFORM_ROTATION:return LV_STYLE_TRANSFORM_ROTATION;
	case CSS_PROP_TRANSFORM_WIDTH:return LV_STYLE_TRANSFORM_WIDTH;
	case CSS_PROP_TRANSFORM_HEIGHT:return LV_STYLE_TRANSFORM_HEIGHT;
	default:return LV_STYLE_PROP_INV;
	}
}

static css_prop css_color_opa(css_prop prop){
	switch(prop){
	case CSS_PROP_BG_COLOR:return CSS_PROP_BG_OPA;
	case CSS_PROP_TEXT_COLOR:return CSS_PROP_TEXT_OPA;
	case CSS_PROP_BORDER_COLOR:return CSS_PROP_BORDER_OPA;
	case CSS_PROP_OUTLINE_COLOR:return CSS_PROP_OUTLINE_OPA;
	case CSS_PROP_SHADOW_COLOR:return CSS_PROP_SHADOW_OPA;
	default:return CSS_PROP_NONE;
	}
}

static int32_t css_anim_path_step_start(const lv_anim_t*anim){
	return anim->end_value;
}

static lv_anim_path_cb_t css_path(uint8_t easing){
	switch(easing){
	case CSS_EASE_LINEAR:return lv_anim_path_linear;
	case CSS_EASE_IN:return lv_anim_path_ease_in;
	case CSS_EASE_IN_OUT:return lv_anim_path_ease_in_out;
	case CSS_EASE_STEP_START:return css_anim_path_step_start;
	case CSS_EASE_STEP_END:return lv_anim_path_step;
	default:return lv_anim_path_ease_out;
	}
}

static void css_style_set(lv_style_t*style,css_prop prop,const css_value*value){
	lv_style_prop_t lvgl=css_lvgl_prop(prop);
	lv_style_value_t set={0};
	if(lvgl==LV_STYLE_PROP_INV)return;
	switch(prop){
	case CSS_PROP_BG_COLOR:
	case CSS_PROP_TEXT_COLOR:
	case CSS_PROP_BORDER_COLOR:
	case CSS_PROP_OUTLINE_COLOR:
	case CSS_PROP_SHADOW_COLOR:
		set.color=lv_color_make(value->red,value->green,value->blue);
		break;
	case CSS_PROP_BG_OPA:
	case CSS_PROP_OPA:
	case CSS_PROP_TEXT_OPA:
	case CSS_PROP_BORDER_OPA:
	case CSS_PROP_OUTLINE_OPA:
	case CSS_PROP_SHADOW_OPA:
		set.num=value->num;
		break;
	case CSS_PROP_TEXT_ALIGN:
		set.num=value->align;
		break;
	case CSS_PROP_TEXT_DECOR:
		set.num=value->decor;
		break;
	case CSS_PROP_BORDER_SIDE:
		set.num=value->border_side;
		break;
	case CSS_PROP_TRANSFORM_SCALE:
		set.num=value->num;
		lv_style_set_prop(style,LV_STYLE_TRANSFORM_SCALE_X,set);
		lv_style_set_prop(style,LV_STYLE_TRANSFORM_SCALE_Y,set);
		return;
	case CSS_PROP_TRANSFORM_ROTATION:
		set.num=css_rotation(value->num);
		break;
	case CSS_PROP_PAD_TOP:
	case CSS_PROP_PAD_BOTTOM:
	case CSS_PROP_PAD_LEFT:
	case CSS_PROP_PAD_RIGHT:
	case CSS_PROP_PAD_ROW:
	case CSS_PROP_PAD_COLUMN:
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_WIDTH:
	case CSS_PROP_HEIGHT:
	case CSS_PROP_MIN_WIDTH:
	case CSS_PROP_MAX_WIDTH:
	case CSS_PROP_MIN_HEIGHT:
	case CSS_PROP_MAX_HEIGHT:
	case CSS_PROP_RADIUS:
	case CSS_PROP_BORDER_WIDTH:
	case CSS_PROP_OUTLINE_WIDTH:
	case CSS_PROP_OUTLINE_PAD:
	case CSS_PROP_SHADOW_WIDTH:
	case CSS_PROP_SHADOW_OFFSET_X:
	case CSS_PROP_SHADOW_OFFSET_Y:
	case CSS_PROP_SHADOW_SPREAD:
	case CSS_PROP_LINE_HEIGHT:
	case CSS_PROP_LETTER_SPACE:
	case CSS_PROP_TRANSFORM_WIDTH:
	case CSS_PROP_TRANSFORM_HEIGHT:
		set.num=css_size(value);
		break;
	default:
		return;
	}
	lv_style_set_prop(style,lvgl,set);
}

static void css_style_transitions(css_style_spec*spec,css_owned_style*owned){
	css_decl*transition=spec->winner[CSS_PROP_TRANSITION];
	unsigned count=0;
	if(!transition||!transition->value.transition_count)return;
	for(unsigned index=0;index<transition->value.transition_count;index++){
		lv_style_prop_t prop=css_lvgl_prop(transition->value.transitions[index]);
		if(prop==LV_STYLE_PROP_INV)continue;
		if(count>=AUX_CSS_MAX_TRANSITIONS)break;
		owned->transition_props[count++]=prop;
	}
	if(!count)return;
	owned->transition_props[count]=0;
	lv_style_transition_dsc_init(
		&owned->transition,owned->transition_props,
		css_path(transition->value.easing),transition->value.duration,
		transition->value.delay,NULL
	);
	owned->has_transition=true;
}

static void css_style_build(css_style_spec*spec,const lv_obj_t*obj){
	css_owned_style*owned=spec->owned;
	lv_style_init(&owned->style);
	for(css_prop prop=CSS_PROP_NONE+1;prop<CSS_PROP_COUNT;prop++){
		css_decl*decl=spec->winner[prop];
		if(!decl||prop==CSS_PROP_FONT_MONO||prop==CSS_PROP_FONT_SIZE||
			prop==CSS_PROP_TRANSITION)continue;
		css_style_set(&owned->style,prop,&decl->value);
	}
	for(css_prop prop=CSS_PROP_NONE+1;prop<CSS_PROP_COUNT;prop++){
		css_decl*decl=spec->winner[prop];
		css_prop opa=css_color_opa(prop);
		if(!decl||opa==CSS_PROP_NONE||decl->value.alpha==255)continue;
		uint32_t opacity=spec->winner[opa]?(uint32_t)spec->winner[opa]->value.num:255U;
		css_value alpha={.num=(int32_t)((opacity*decl->value.alpha+127U)/255U)};
		css_style_set(&owned->style,opa,&alpha);
	}
	css_decl*family=spec->winner[CSS_PROP_FONT_MONO];
	css_decl*size=spec->winner[CSS_PROP_FONT_SIZE];
	if(family||size){
		uint32_t px=size?(uint32_t)size->value.num:
			aux_lv_font_px_of(lv_obj_get_style_text_font(obj,spec->part));
		if(!px)px=16U;
		const lv_font_t*font=family&&family->value.num?
			aux_lv_font_mono_px(px):aux_lv_font_px(px);
		lv_style_value_t value={.ptr=font};
		lv_style_set_prop(&owned->style,LV_STYLE_TEXT_FONT,value);
	}
	css_style_transitions(spec,owned);
	if(owned->has_transition){
		lv_style_value_t value={.ptr=&owned->transition};
		lv_style_set_prop(&owned->style,LV_STYLE_TRANSITION,value);
	}
}

static unsigned css_state_variants(uint8_t states,lv_state_t output[2]){
	lv_state_t value=0;
	if(states&CSS_STATE_PRESSED)value|=LV_STATE_PRESSED;
	if(states&CSS_STATE_CHECKED)value|=LV_STATE_CHECKED;
	if(states&CSS_STATE_DISABLED)value|=LV_STATE_DISABLED;
	output[0]=value;
	if(!(states&CSS_STATE_FOCUSED)){
		output[1]=0;
		return 1;
	}
	output[0]|=LV_STATE_FOCUSED;
	output[1]=value|LV_STATE_FOCUS_KEY;
	return 2;
}

static void css_spec_diff(const css_style_spec*base,css_style_spec*spec){
	bool keep_opa[CSS_PROP_COUNT]={false};
	unsigned count=0;
	for(css_prop prop=CSS_PROP_NONE+1;prop<CSS_PROP_COUNT;prop++){
		css_decl*a=base->winner[prop],*b=spec->winner[prop];
		if(a&&b&&a->value.alpha!=b->value.alpha){
			css_prop opa=css_color_opa(prop);
			if(opa!=CSS_PROP_NONE)keep_opa[opa]=true;
		}
	}
	for(css_prop prop=CSS_PROP_NONE+1;prop<CSS_PROP_COUNT;prop++){
		css_decl*a=base->winner[prop],*b=spec->winner[prop];
		if(a&&b&&css_value_equal(&a->value,&b->value)&&!keep_opa[prop])
			spec->winner[prop]=NULL;
		if(spec->winner[prop])count++;
	}
	spec->properties=count;
}

static int css_spec_install(
	lv_obj_t*obj,css_style_spec specs[CSS_OBJECT_STYLE_MAX],
	unsigned*spec_count,unsigned*selector_count,css_obj_meta**meta,css_style_spec*spec
){
	lv_state_t variants[2];
	if(!spec->properties||css_spec_duplicate(specs,*spec_count,spec))return 0;
	if(*spec_count>=CSS_OBJECT_STYLE_MAX){errno=E2BIG;return -1;}
	spec->selectors=css_state_variants(spec->states,variants);
	if(*selector_count+spec->selectors>CSS_OBJECT_STYLE_MAX){errno=E2BIG;return -1;}
	if(lv_obj_get_style_count(obj)+*selector_count+spec->selectors>63U){
		errno=E2BIG;return -1;
	}
	if(!(spec->owned=calloc(1,sizeof(*spec->owned))))return -1;
	css_style_build(spec,obj);
	if(!(*meta=css_meta_get(obj,true))){
		lv_style_reset(&spec->owned->style);
		free(spec->owned);spec->owned=NULL;
		return -1;
	}
	for(unsigned variant=0;variant<spec->selectors;variant++)
		lv_obj_add_style(obj,&spec->owned->style,spec->part|variants[variant]);
	if(css_meta_style_add(*meta,spec->owned)<0){
		lv_obj_remove_style(obj,&spec->owned->style,LV_PART_ANY|LV_STATE_ANY);
		lv_style_reset(&spec->owned->style);
		free(spec->owned);spec->owned=NULL;
		return -1;
	}
	*selector_count+=spec->selectors;
	specs[(*spec_count)++]=*spec;
	return 0;
}

static int css_apply_layers(const aux_css_sheet*const layers[CSS_LAYER_COUNT],lv_obj_t*obj){
	css_style_spec*specs;
	unsigned spec_count=0,selector_count=0;
	uint8_t used_states=0;
	lv_part_t parts[8];
	unsigned part_count=0;
	css_obj_meta*meta=css_meta_find(obj);
	if(meta)css_meta_styles_clear(meta);
	if(!(specs=calloc(CSS_OBJECT_STYLE_MAX,sizeof(*specs))))return -1;
	for(int layer=0;layer<CSS_LAYER_COUNT;layer++)
	for(size_t rule_index=0;layers[layer]&&rule_index<layers[layer]->rule_count;rule_index++){
		const css_rule*rule=&layers[layer]->rules[rule_index];
		for(unsigned selector_index=0;selector_index<rule->selector_count;selector_index++){
			const css_selector*selector=&rule->selectors[selector_index];
			const css_compound*right=&selector->compounds[selector->count-1];
			if(!css_selector_match(selector,selector->count-1,obj))continue;
			lv_part_t part=css_part(right);
			bool known=false;
			for(unsigned index=0;index<part_count;index++)
				if(parts[index]==part)known=true;
			if(!known&&part_count<sizeof(parts)/sizeof(parts[0]))parts[part_count++]=part;
			used_states|=right->states;
		}
	}
	for(unsigned part_index=0;part_index<part_count;part_index++){
		css_style_spec base={.part=parts[part_index]};
		base.properties=css_compute(layers,obj,base.part,0,base.winner);
		if(css_spec_install(obj,specs,&spec_count,&selector_count,&meta,&base)<0)
			goto fail;
		for(unsigned states=0;states<16U;states++){
			css_style_spec spec={.part=parts[part_index],.states=(uint8_t)states};
			if(!states||(states&~used_states))continue;
			spec.properties=css_compute(layers,obj,spec.part,spec.states,spec.winner);
			if(!spec.properties)continue;
			css_spec_diff(&base,&spec);
			if(css_spec_install(obj,specs,&spec_count,&selector_count,&meta,&spec)<0)
				goto fail;
		}
	}
	free(specs);
	return 0;
fail:
	if(meta)css_meta_styles_clear(meta);
	free(specs);
	return -1;
}

/* Too many rules for one object fail the sheet, but never because of the base below it. */
static int css_apply_object_style(const aux_css_sheet*sheet,lv_obj_t*obj){
	const aux_css_sheet*layers[CSS_LAYER_COUNT]={
		[CSS_LAYER_BASE]=css_base==sheet?NULL:css_base,[CSS_LAYER_SHEET]=sheet,
	};
	if(css_apply_layers(layers,obj)==0)return 0;
	if(!layers[CSS_LAYER_BASE]||errno!=E2BIG)return -1;
	layers[CSS_LAYER_BASE]=NULL;
	return css_apply_layers(layers,obj);
}

/* An object with styles has the base below them already. */
static int css_apply_base_tree(lv_obj_t*obj,unsigned depth){
	const aux_css_sheet*layers[CSS_LAYER_COUNT]={[CSS_LAYER_BASE]=css_base};
	const css_obj_meta*meta=css_meta_find(obj);
	if(depth>=AUX_CSS_TREE_DEPTH_MAX){errno=E2BIG;return -1;}
	if(!(meta&&meta->style_count)&&css_apply_layers(layers,obj)<0)return -1;
	uint32_t count=lv_obj_get_child_count(obj);
	for(uint32_t index=0;index<count;index++)
		if(css_apply_base_tree(lv_obj_get_child(obj,index),depth+1U)<0)return -1;
	return 0;
}

static int css_apply_tree(const aux_css_sheet*sheet,lv_obj_t*obj,unsigned depth){
	if(depth>=AUX_CSS_TREE_DEPTH_MAX){errno=E2BIG;return -1;}
	if(css_apply_object_style(sheet,obj)<0)return -1;
	uint32_t count=lv_obj_get_child_count(obj);
	for(uint32_t index=0;index<count;index++)
		if(css_apply_tree(sheet,lv_obj_get_child(obj,index),depth+1U)<0)return -1;
	return 0;
}

static void css_clear_tree(lv_obj_t*obj,unsigned depth){
	if(depth>=AUX_CSS_TREE_DEPTH_MAX)return;
	css_obj_meta*meta=css_meta_find(obj);
	if(meta)css_meta_styles_clear(meta);
	uint32_t count=lv_obj_get_child_count(obj);
	for(uint32_t index=0;index<count;index++)
		css_clear_tree(lv_obj_get_child(obj,index),depth+1U);
}

int aux_css_apply_object(const aux_css_sheet*sheet,lv_obj_t*obj){
	if(!sheet||!obj){errno=EINVAL;return -1;}
	if(css_apply_object_style(sheet,obj)<0){
		int saved=errno;
		css_obj_meta*meta=css_meta_find(obj);
		if(meta)css_meta_styles_clear(meta);
		fprintf(stderr,"css: %s: apply failed: %s\n",sheet->path,strerror(saved));
		errno=saved;
		return -1;
	}
	return 0;
}

int aux_css_apply(const aux_css_sheet*sheet,lv_obj_t*root){
	if(!sheet||!root){errno=EINVAL;return -1;}
	css_clear_tree(root,0);
	if(css_apply_tree(sheet,root,0)<0){
		int saved=errno;
		css_clear_tree(root,0);
		fprintf(stderr,"css: %s: apply failed: %s\n",sheet->path,strerror(saved));
		errno=saved;
		return -1;
	}
	return 0;
}

void aux_css_set_base(const aux_css_sheet*sheet){
	css_base=sheet;
}

int aux_css_apply_base(lv_obj_t*root){
	if(!root){errno=EINVAL;return -1;}
	return css_base?css_apply_base_tree(root,0):0;
}

void aux_css_clear(lv_obj_t*root){
	if(root)css_clear_tree(root,0);
}
