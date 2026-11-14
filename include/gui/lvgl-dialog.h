/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_DIALOG_H
#define AUXILIARYOS_GUI_LVGL_DIALOG_H

#include<gui/lvgl-window.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct aux_lv_dialog aux_lv_dialog;

typedef enum aux_lv_dialog_kind{
	AUX_LV_DIALOG_MESSAGE,
	AUX_LV_DIALOG_CONFIRM,
	AUX_LV_DIALOG_ERROR,
	AUX_LV_DIALOG_INPUT,
	AUX_LV_DIALOG_PROGRESS,
	AUX_LV_DIALOG_CUSTOM,
}aux_lv_dialog_kind;

typedef enum aux_lv_dialog_response{
	AUX_LV_DIALOG_CANCEL,
	AUX_LV_DIALOG_ACCEPT,
	AUX_LV_DIALOG_SECONDARY,
}aux_lv_dialog_response;

typedef void(*aux_lv_dialog_build_fn)(lv_obj_t*content,void*opaque);
typedef void(*aux_lv_dialog_done_fn)(
	void*opaque,aux_lv_dialog_response response,const char*text
);
typedef void(*aux_lv_dialog_destroy_fn)(void*opaque);
/* Runs once before accepted custom content is destroyed; false keeps it open. */
typedef bool(*aux_lv_dialog_submit_fn)(void*opaque);

struct aux_lv_dialog_options{
	aux_lv_dialog_kind kind;
	const char*title;
	const char*message;
	const char*accept_label;
	const char*cancel_label;
	const char*secondary_label;
	const char*initial_text;
	uint32_t width;
	uint64_t progress;
	uint64_t progress_maximum;
	bool cancellable;
	bool secure_input;
	aux_lv_dialog_build_fn build;
	void*build_opaque;
	aux_lv_dialog_submit_fn submit;
	aux_lv_dialog_destroy_fn destroy;
	void*destroy_opaque;
};

extern aux_lv_dialog*aux_lv_dialog_show(
	aux_lv_window*parent,const struct aux_lv_dialog_options*options,
	aux_lv_dialog_done_fn done,void*opaque
);
extern lv_obj_t*aux_lv_dialog_content(aux_lv_dialog*dialog);
extern lv_obj_t*aux_lv_dialog_input(aux_lv_dialog*dialog);
extern aux_lv_window*aux_lv_dialog_window(aux_lv_dialog*dialog);
extern lv_obj_t*aux_lv_dialog_action(
	aux_lv_dialog*dialog,const char*label,bool primary
);
extern int aux_lv_dialog_set_progress(
	aux_lv_dialog*dialog,uint64_t progress,uint64_t maximum
);
/* Completes a custom action through the same one-shot callback as built-in actions. */
extern int aux_lv_dialog_complete(
	aux_lv_dialog*dialog,aux_lv_dialog_response response
);
/* Close cancels queued responses and never calls done, including owner teardown. */
extern void aux_lv_dialog_close(aux_lv_dialog*dialog);
/* Clear handles in done/destroy. Owner teardown completes with CANCEL, then destroy. */
/* Widgets and the handle are invalid in done/destroy; text lasts through done. */

#ifdef __cplusplus
}
#endif

#endif
