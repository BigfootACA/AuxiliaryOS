/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_MIME_H
#define AUXILIARYOS_GUI_MIME_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_MIME_SAMPLE_MAX 512U
#define GUI_MIME_TYPE_MAX 64U
#define GUI_MIME_PATTERN_MAX 128U
#define GUI_MIME_MAGIC_MAX 64U
#define GUI_MIME_DATABASE_PATH "/usr/share/mime/packages/auxiliaryos.xml"

typedef struct gui_mime_database gui_mime_database;

extern bool gui_mime_type_valid(const char*type);
extern int gui_mime_database_load(gui_mime_database*database,const char*path);
extern void gui_mime_database_clear(gui_mime_database*database);
extern const char*gui_mime_canonical_type(
	const gui_mime_database*database,const char*type
);
extern const char*gui_mime_detect(
	const gui_mime_database*database,const char*path,
	const void*sample,size_t sample_size
);

struct gui_mime_database{
	void*types;
	size_t count;
	size_t capacity;
};

#ifdef __cplusplus
}
#endif

#endif
