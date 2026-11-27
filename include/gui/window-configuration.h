/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WINDOW_CONFIGURATION_H
#define AUXILIARYOS_GUI_WINDOW_CONFIGURATION_H

#include <gui/form-factor.h>
#include <ipcbus.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_WINDOW_CONFIGURATION_PROPERTY "Configuration"
#define GUI_WINDOW_CONFIGURATION_CHANNEL "ConfigurationChanged"
#define GUI_WINDOW_CONFIGURATION_STRING_MAX 32U

typedef struct gui_window_configuration gui_window_configuration;
typedef struct gui_window_configuration_bus gui_window_configuration_bus;
struct gui_window_configuration{
	uint64_t revision;
	uint64_t output_generation;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint32_t content_width;
	uint32_t content_height;
	uint32_t width_dp;
	uint32_t height_dp;
	gui_size_class width_class;
	gui_size_class height_class;
	char desktop_type[GUI_WINDOW_CONFIGURATION_STRING_MAX];
	char orientation[GUI_WINDOW_CONFIGURATION_STRING_MAX];
	char posture[GUI_WINDOW_CONFIGURATION_STRING_MAX];
	char input[GUI_WINDOW_CONFIGURATION_STRING_MAX];
	uint32_t dpi;
	uint32_t rotation;
};

struct gui_window_configuration_bus{
	int bus;
	int property;
	int channel;
	char path[IPCBUS_PATH_MAX];
	gui_window_configuration current;
	bool event_pending;
	bool initialized;
};

extern int gui_window_configuration_validate(
	const gui_window_configuration*configuration
);
extern int gui_window_configuration_write(
	ipcbus_writer*writer,const gui_window_configuration*configuration
);
extern int gui_window_configuration_parse(
	ipcbus_view value,gui_window_configuration*configuration
);
extern int gui_window_configuration_publish_init(
	gui_window_configuration_bus*publisher,int bus,const char*path,
	const gui_window_configuration*configuration
);
/* Restrict reads to the window owner UID and the shell role GID. */
extern int gui_window_configuration_set_access(
	gui_window_configuration_bus*publisher,uint32_t uid,uint32_t gid
);
extern int gui_window_configuration_publish(
	gui_window_configuration_bus*publisher,
	const gui_window_configuration*configuration
);
extern bool gui_window_configuration_equal(
	const gui_window_configuration*left,const gui_window_configuration*right
);
extern void gui_window_configuration_close(
	gui_window_configuration_bus*publisher
);
extern int gui_window_configuration_read(
	int bus,const char*path,gui_window_configuration*configuration
);
extern int gui_window_configuration_watch(
	int bus,const char*path,ipcbus_event_cb callback,
	void*userdata
);

extern int gui_window_configuration_path(
	const char*wm_path,uint32_t window_id,char*path,size_t capacity
);

#ifdef __cplusplus
}
#endif

#endif
