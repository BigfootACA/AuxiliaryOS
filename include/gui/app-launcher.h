/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_APP_LAUNCHER_H
#define AUXILIARYOS_GUI_APP_LAUNCHER_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/app-registry.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_APP_LAUNCHER_SAMPLE_MAX       512U
#define GUI_APP_LAUNCHER_ARGUMENT_MAX     6U
#define GUI_APP_LAUNCHER_EXTENSION_NAME_MAX 32U
#define GUI_APP_LAUNCHER_MEDIA_TYPE_MAX   64U
#define GUI_APP_LAUNCHER_PATH_MAX         4096U

typedef struct gui_app_launcher_file_info gui_app_launcher_file_info;
typedef struct gui_app_association gui_app_association;
typedef struct gui_app_launcher_options gui_app_launcher_options;
typedef struct gui_app_launcher_request gui_app_launcher_request;
typedef struct gui_app_launcher_backend gui_app_launcher_backend;

struct gui_app_launcher_file_info{
	uint32_t mode;
	const char*media_type;
	size_t sample_size;
	uint8_t sample[GUI_APP_LAUNCHER_SAMPLE_MAX];
};

struct gui_app_association{
	const char*media_type;
	const char*const*extensions;
	size_t extension_count;
	const char*handler;
	bool graphical;
};

struct gui_app_launcher_options{
	const gui_app_association*associations;
	size_t association_count;
	const gui_app_registry*registry;
	const char*default_app_id;
	unsigned display;
	bool pass_display;
};

struct gui_app_launcher_request{
	const char*app_id;
	const char*program;
	char*arguments[GUI_APP_LAUNCHER_ARGUMENT_MAX];
	size_t argument_count;
	const char*media_type;
	char display[16];
	bool graphical;
};

struct gui_app_launcher_backend{
	int(*inspect)(void*opaque,const char*path,gui_app_launcher_file_info*info);
	int(*execute)(void*opaque,const gui_app_launcher_request*request);
};

extern const gui_app_launcher_backend*gui_app_launcher_posix_backend(void);
extern const char*gui_app_launcher_detect_type(
	const char*path,const gui_app_launcher_file_info*info
);
extern int gui_app_launcher_resolve(
	const char*path,const gui_app_launcher_file_info*info,
	const gui_app_launcher_options*options,gui_app_launcher_request*request
);
extern int gui_app_launcher_open(const char*path,const gui_app_launcher_options*options);
extern int gui_app_launcher_open_with_backend(
	const char*path,const gui_app_launcher_options*options,
	const gui_app_launcher_backend*backend,void*opaque
);

#ifdef __cplusplus
}
#endif

#endif
