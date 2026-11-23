/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_GUI_WIDGET_ACTIVITY_H
#define AUXILIARYOS_GUI_WIDGET_ACTIVITY_H

#include<ipcbus.h>

typedef enum gui_widget_kind{
	GUI_WIDGET_FILE,
	GUI_WIDGET_INPUT,
	GUI_WIDGET_MESSAGE,
}gui_widget_kind;

#define GUI_WIDGET_CHOICES_MAX 16
#define GUI_WIDGET_TEXT_MAX 1024
#define GUI_WIDGET_TIMEOUT_MAX 120000

extern const char*gui_widget_path(gui_widget_kind kind);
/* The call belongs to bus; closing it withdraws the request. */
extern int gui_widget_start(int bus,gui_widget_kind kind,ipcbus_writer*options,
	ipcbus_done_cb done,void*opaque);
#endif
