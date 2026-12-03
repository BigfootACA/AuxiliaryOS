/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_TASK_CONTEXT_H
#define AUXILIARYOS_TASK_CONTEXT_H
#include<sys/types.h>

#define GUI_TASK_PATH "/desktop/tasks"
#define GUI_TASK_EVENTS "Events"
#define GUI_TASK_ID_MAX 40U
#define GUI_TASK_PACKAGE_MAX 128U
#define GUI_TASK_LIMIT 64U
#define GUI_TASKS_PER_UID 8U

/* The returned handle keeps this bus bound until closed. */
extern int gui_task_bind(int bus,char task[GUI_TASK_ID_MAX]);
#endif
