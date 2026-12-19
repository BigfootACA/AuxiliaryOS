/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef WIDGET_ACTIVITY_H
#define WIDGET_ACTIVITY_H
#include<gui/lvgl-window.h>
#include<gui/widget-activity.h>
#include<lvgl.h>

typedef struct widget_option{
	char id[65],label[256];
	int fd;
	lv_obj_t*control;
}widget_option;

typedef struct widget_request{
	ipcbus_call*call;
	uint64_t bus,deadline;
	int64_t id;
	uid_t uid;
	char title[129],message[GUI_WIDGET_TEXT_MAX+1],initial[GUI_WIDGET_TEXT_MAX+1];
	char accept[65],cancel[65];
	size_t count;
	bool multiple;
	widget_option options[GUI_WIDGET_CHOICES_MAX];
}widget_request;

typedef struct widget_service{
	int bus;
	gui_widget_kind kind;
	widget_request*queue[8];
	size_t count;
	aux_lv_window*window;
	lv_obj_t*input;
	int response;
	uint64_t tick;
	const gui_window_client_ops*ops;
	void*opaque;
}widget_service;

#define WIDGET_QUEUE_PER_UID_MAX 4U

extern int widget_open(widget_service*s,int bus,gui_widget_kind kind,const char*path);
extern void widget_close(widget_service*s);
extern int widget_step(widget_service*s,int timeout);
extern int widget_read(widget_request*r,gui_widget_kind kind,ipcbus_view map);
extern void widget_free(widget_request*r);
extern int widget_show(widget_service*s);
extern void widget_hide(widget_service*s);
extern int widget_answer(widget_service*s,ipcbus_writer*w,unsigned choice);
extern uint64_t widget_now(void);
#endif
