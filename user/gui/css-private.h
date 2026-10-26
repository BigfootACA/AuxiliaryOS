/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_GUI_CSS_PRIVATE_H
#define AUXILIARYOS_USER_GUI_CSS_PRIVATE_H

#include<gui/css.h>
#include<stddef.h>
#include<stdint.h>

#define AUX_CSS_MAX_RULES 4096U
#define AUX_CSS_MAX_SELECTORS 8U
#define AUX_CSS_MAX_COMPOUNDS 8U
#define AUX_CSS_MAX_CLASSES 8U
#define AUX_CSS_MAX_DECLS 65536U
#define AUX_CSS_MAX_TOKENS 256U
#define AUX_CSS_MAX_TRANSITIONS 8U
#define AUX_CSS_SOURCE_MAX (512U*1024U)
#define AUX_CSS_VALUE_MAX 8192U
#define AUX_CSS_SELECTOR_MAX 512U
#define AUX_CSS_TOKEN_VALUE_MAX 256U

typedef enum css_prop{
	CSS_PROP_NONE,
	CSS_PROP_BG_COLOR,CSS_PROP_BG_OPA,
	CSS_PROP_TEXT_COLOR,CSS_PROP_OPA,CSS_PROP_TEXT_OPA,
	CSS_PROP_TEXT_ALIGN,CSS_PROP_TEXT_DECOR,CSS_PROP_LINE_HEIGHT,CSS_PROP_LETTER_SPACE,
	CSS_PROP_WIDTH,CSS_PROP_HEIGHT,CSS_PROP_MIN_WIDTH,CSS_PROP_MAX_WIDTH,
	CSS_PROP_MIN_HEIGHT,CSS_PROP_MAX_HEIGHT,
	CSS_PROP_PAD_TOP,CSS_PROP_PAD_BOTTOM,CSS_PROP_PAD_LEFT,CSS_PROP_PAD_RIGHT,
	CSS_PROP_PAD_ROW,CSS_PROP_PAD_COLUMN,
	CSS_PROP_MARGIN_TOP,CSS_PROP_MARGIN_BOTTOM,CSS_PROP_MARGIN_LEFT,CSS_PROP_MARGIN_RIGHT,
	CSS_PROP_RADIUS,
	CSS_PROP_BORDER_WIDTH,CSS_PROP_BORDER_COLOR,CSS_PROP_BORDER_OPA,CSS_PROP_BORDER_SIDE,
	CSS_PROP_OUTLINE_WIDTH,CSS_PROP_OUTLINE_COLOR,CSS_PROP_OUTLINE_OPA,CSS_PROP_OUTLINE_PAD,
	CSS_PROP_SHADOW_WIDTH,CSS_PROP_SHADOW_COLOR,CSS_PROP_SHADOW_OPA,
	CSS_PROP_SHADOW_OFFSET_X,CSS_PROP_SHADOW_OFFSET_Y,CSS_PROP_SHADOW_SPREAD,
	CSS_PROP_FONT_SIZE,CSS_PROP_FONT_MONO,
	CSS_PROP_TRANSFORM_SCALE,CSS_PROP_TRANSFORM_ROTATION,
	CSS_PROP_TRANSFORM_WIDTH,CSS_PROP_TRANSFORM_HEIGHT,
	CSS_PROP_TRANSITION,
	CSS_PROP_COUNT,
}css_prop;

typedef enum css_unit{
	CSS_UNIT_PX,
	CSS_UNIT_PCT,
	CSS_UNIT_AUTO,
	CSS_UNIT_CONTENT,
}css_unit;

typedef struct css_value{
	int32_t num;
	uint8_t red,green,blue,alpha;
	uint8_t unit;
	uint8_t align,decor,border_side;
	uint8_t easing;
	css_prop transitions[AUX_CSS_MAX_TRANSITIONS];
	uint8_t transition_count;
	uint32_t duration,delay;
}css_value;

typedef struct css_compound{
	char type[48];
	char id[64];
	char classes[AUX_CSS_MAX_CLASSES][48];
	uint8_t class_count;
	uint8_t states;
	uint8_t part;
	uint8_t universal;
}css_compound;

/* States are CSS bits; focused covers both LVGL focus states when applied. */
enum{
	CSS_STATE_PRESSED=1U<<0,
	CSS_STATE_CHECKED=1U<<1,
	CSS_STATE_FOCUSED=1U<<2,
	CSS_STATE_DISABLED=1U<<3,
};

enum{
	CSS_PART_MAIN,
	CSS_PART_INDICATOR,
	CSS_PART_KNOB,
	CSS_PART_SCROLLBAR,
	CSS_PART_SELECTED,
	CSS_PART_CURSOR,
	CSS_PART_ITEMS,
	CSS_PART_PLACEHOLDER,
};

enum{
	CSS_EASE_LINEAR,
	CSS_EASE_IN,
	CSS_EASE_OUT,
	CSS_EASE_IN_OUT,
	CSS_EASE_STEP_START,
	CSS_EASE_STEP_END,
};

typedef struct css_selector{
	css_compound compounds[AUX_CSS_MAX_COMPOUNDS];
	uint8_t count;
	uint8_t ids,classes,types;
}css_selector;

typedef struct css_decl{
	css_prop prop;
	css_value value;
	uint32_t order;
}css_decl;

typedef struct css_rule{
	css_selector selectors[AUX_CSS_MAX_SELECTORS];
	uint8_t selector_count;
	css_decl*decls;
	size_t decl_count,decl_capacity;
}css_rule;

typedef struct css_token{
	char name[AUX_CSS_TOKEN_NAME_MAX];
	char value[AUX_CSS_TOKEN_VALUE_MAX];
}css_token;

struct aux_css_sheet{
	char path[AUX_CSS_PATH_MAX];
	css_rule*rules;
	size_t rule_count,rule_capacity;
	css_token tokens[AUX_CSS_MAX_TOKENS];
	size_t token_count;
	unsigned warnings;
	aux_css_diag warning[AUX_CSS_WARNING_MAX];
	uint32_t next_order;
};

extern int css_value_color(const char*text,size_t length,css_value*value);
extern int css_value_size(const char*text,size_t length,css_value*value);
extern int css_value_opa(const char*text,size_t length,css_value*value);
extern bool css_value_equal(const css_value*first,const css_value*second);
extern const char*css_prop_name(css_prop prop);
extern css_prop css_prop_from_name(const char*name,size_t length);

#endif
