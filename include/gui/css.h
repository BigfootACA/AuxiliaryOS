/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_CSS_H
#define AUXILIARYOS_GUI_CSS_H

#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define AUX_CSS_PATH_MAX 256U
#define AUX_CSS_MESSAGE_MAX 192U
#define AUX_CSS_TOKEN_NAME_MAX 64U
#define AUX_CSS_WARNING_MAX 32U
#define AUX_CSS_TREE_DEPTH_MAX 256U

typedef struct aux_css_sheet aux_css_sheet;
typedef struct aux_css_diag{
	char path[AUX_CSS_PATH_MAX];
	char message[AUX_CSS_MESSAGE_MAX];
	unsigned line,column;
	int error;
}aux_css_diag;

/*
 * Parse a bounded CSS source; warnings are skipped, syntax errors fail the sheet.
 * Times use CSS s/ms units; scale accepts numbers or percentages; angles accept
 * deg/rad/turn/grad.
 */
extern aux_css_sheet*aux_css_parse(
	const char*text,size_t length,const char*path,aux_css_diag*diag
);
extern void aux_css_free(aux_css_sheet*sheet);
extern size_t aux_css_rule_count(const aux_css_sheet*sheet);
extern unsigned aux_css_warning_count(const aux_css_sheet*sheet);
/* Warnings from a successful parse, in source order; count includes all of them. */
extern bool aux_css_warning_get(
	const aux_css_sheet*sheet,unsigned index,aux_css_diag*diag
);
/* A :root custom property, without its leading --. */
extern const char*aux_css_token(const aux_css_sheet*sheet,const char*name);

/* CSS names and classes live beside LVGL, leaving lv_obj user_data to the application. */
extern int aux_css_set_name(lv_obj_t*obj,const char*name);
extern const char*aux_css_get_name(const lv_obj_t*obj);
extern int aux_css_set_class(lv_obj_t*obj,const char*classes);
extern const char*aux_css_get_class(const lv_obj_t*obj);
extern int aux_css_add_class(lv_obj_t*obj,const char*name);
extern int aux_css_remove_class(lv_obj_t*obj,const char*name);

/* Apply to root and descendants within AUX_CSS_TREE_DEPTH_MAX; another sheet replaces ours. */
extern int aux_css_apply(const aux_css_sheet*sheet,lv_obj_t*root);
/* Recompute one object after a class or name change. */
extern int aux_css_apply_object(const aux_css_sheet*sheet,lv_obj_t*obj);
/*
 * Rules below those of any sheet applied from here on, as a theme's are; NULL for none.
 * The caller keeps the sheet for as long as it is set. apply_base gives them to the
 * objects under root that no sheet styled, and leaves the others as they are.
 */
extern void aux_css_set_base(const aux_css_sheet*sheet);
extern int aux_css_apply_base(lv_obj_t*root);
extern void aux_css_clear(lv_obj_t*root);

#endif
