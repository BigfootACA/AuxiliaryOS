/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_RESOURCE_QUALIFIER_H
#define AUXILIARYOS_GUI_RESOURCE_QUALIFIER_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define GUI_RESOURCE_MAX_ENTRIES 256U
#define GUI_RESOURCE_MAX_VARIANTS 32U
#define GUI_RESOURCE_MAX_LOCALES 16U
#define GUI_RESOURCE_KEY_MAX 63U
#define GUI_RESOURCE_LOCALE_MAX 12U
#define GUI_RESOURCE_XML_MAX (128U*1024U)
#define GUI_RESOURCE_TEXT_MAX 4096U

typedef enum gui_resource_kind{
	GUI_RESOURCE_LAYOUT,
	GUI_RESOURCE_TEXT,
}gui_resource_kind;

typedef enum gui_resource_appearance{
	GUI_RESOURCE_APPEARANCE_LIGHT,
	GUI_RESOURCE_APPEARANCE_DARK,
}gui_resource_appearance;

typedef struct gui_resource_blob{
	const void*data;
	size_t length;
}gui_resource_blob;

typedef struct gui_resource_entry{
	gui_resource_kind kind;
	const char*key;
	const char*locale;
	uint32_t min_width_dp;
	gui_resource_appearance appearance;
	bool has_appearance;
	size_t data_index;
}gui_resource_entry;

typedef struct gui_resource_catalog{
	const gui_resource_entry*entries;
	size_t entry_count;
	const gui_resource_blob*blobs;
	size_t blob_count;
}gui_resource_catalog;

typedef struct gui_resource_validated_catalog{
	const gui_resource_entry*entries;
	size_t entry_count;
	const gui_resource_blob*blobs;
	size_t blob_count;
	uint64_t validation_tag;
}gui_resource_validated_catalog;

typedef struct gui_resource_config{
	const char*const*locales;
	size_t locale_count;
	uint64_t width_dp;
	bool width_known;
	gui_resource_appearance appearance;
	bool appearance_known;
}gui_resource_config;

typedef struct gui_resource_view{
	const gui_resource_entry*entry;
	const void*data;
	size_t length;
	size_t data_index;
}gui_resource_view;

extern int gui_resource_catalog_validate(
	const gui_resource_catalog*catalog,
	gui_resource_validated_catalog*validated
);
extern int gui_resource_resolve(
	const gui_resource_validated_catalog*catalog,
	const gui_resource_config*config,
	gui_resource_kind kind,const char*key,gui_resource_view*view
);
extern int gui_resource_width_dp(
	uint64_t content_width_px,uint32_t logical_dpi,uint64_t*width_dp
);

#endif
