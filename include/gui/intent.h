/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_GUI_INTENT_H
#define AUXILIARYOS_GUI_INTENT_H

#include<gui/app-registry.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define GUI_INTENT_ENCODED_MAX 65536U
#define GUI_INTENT_ACTION_MAX 160U
#define GUI_INTENT_MIME_MAX 128U
#define GUI_INTENT_URI_MAX 1024U
#define GUI_INTENT_ID_MAX 128U
#define GUI_INTENT_COMPONENT_MAX 256U
#define GUI_INTENT_PERMISSION_MAX 160U
#define GUI_INTENT_CATEGORY_MAX 8U
#define GUI_INTENT_FILTER_MAX 8U
#define GUI_INTENT_DATA_MAX 8U
#define GUI_INTENT_ACTION_PER_FILTER 8U
#define GUI_INTENT_EXTRAS_MAX 32768U
#define GUI_ACTIVITY_CATALOG_MAX 64U
#define GUI_INTENT_ACTION_MAIN "org.auxiliaryos.intent.action.MAIN"
#define GUI_INTENT_ACTION_VIEW "org.auxiliaryos.intent.action.VIEW"
#define GUI_INTENT_CATEGORY_LAUNCHER "org.auxiliaryos.intent.category.LAUNCHER"

typedef struct gui_intent_data gui_intent_data;
typedef struct gui_intent_filter gui_intent_filter;
typedef struct gui_activity_record gui_activity_record;
typedef struct gui_activity_catalog gui_activity_catalog;
typedef struct gui_intent gui_intent;

struct gui_intent_data{
	char mime[GUI_INTENT_MIME_MAX];
	char scheme[32];
	char host[128];
	int port;
	char path_prefix[256];
};

struct gui_intent_filter{
	char actions[GUI_INTENT_ACTION_PER_FILTER][GUI_INTENT_ACTION_MAX];
	size_t action_count;
	char categories[GUI_INTENT_CATEGORY_MAX][GUI_INTENT_ACTION_MAX];
	size_t category_count;
	gui_intent_data data[GUI_INTENT_DATA_MAX];
	size_t data_count;
};

struct gui_activity_record{
	char package[GUI_INTENT_ID_MAX];
	char id[GUI_INTENT_ID_MAX];
	char component[GUI_INTENT_COMPONENT_MAX];
	char permission[GUI_INTENT_PERMISSION_MAX];
	char launch_mode[32];
	bool exported;
	bool removed;
	uint32_t user;
	unsigned instance_limit;
	uint64_t generation;
	gui_intent_filter filters[GUI_INTENT_FILTER_MAX];
	size_t filter_count;
};

struct gui_activity_catalog{
	gui_activity_record*items;
	size_t count;
	size_t capacity;
	uint64_t epoch;
	uint64_t revision;
};

struct gui_intent{
	char action[GUI_INTENT_ACTION_MAX];
	char type[GUI_INTENT_MIME_MAX];
	char data[GUI_INTENT_URI_MAX];
	char categories[GUI_INTENT_CATEGORY_MAX][GUI_INTENT_ACTION_MAX];
	size_t category_count;
	char package[GUI_INTENT_ID_MAX];
	char component[GUI_INTENT_COMPONENT_MAX];
	const void*extras;
	size_t extras_len;
};

extern void gui_activity_catalog_init(gui_activity_catalog*catalog);
extern void gui_activity_catalog_clear(gui_activity_catalog*catalog);
extern int gui_activity_catalog_add(
	gui_activity_catalog*catalog,const gui_activity_record*record
);
extern int gui_activity_catalog_remove(gui_activity_catalog*catalog,const char*component);
extern int gui_activity_catalog_set_generation(
	gui_activity_catalog*catalog,const char*component,uint64_t generation
);
extern int gui_activity_catalog_set_permission(
	gui_activity_catalog*catalog,const char*component,const char*permission
);
extern int gui_activity_catalog_set_epoch(gui_activity_catalog*catalog,uint64_t epoch);
extern void gui_activity_catalog_summary(
	const gui_activity_catalog*catalog,uint64_t*epoch,uint64_t*revision,size_t*count
);
extern const gui_activity_record*gui_activity_catalog_find(
	const gui_activity_catalog*catalog,const char*component
);
extern int gui_activity_catalog_import_entry(
	gui_activity_catalog*catalog,const gui_app_registry_entry*entry
);
struct pkgd_manifest;
struct pkgd_instance_policy;
extern int gui_activity_catalog_import_manifest(
	gui_activity_catalog*catalog,const struct pkgd_manifest*manifest,
	uint32_t user,uint64_t generation,const struct pkgd_instance_policy*policy
);
#endif
