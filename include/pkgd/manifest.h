/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PKGD_MANIFEST_H
#define AUXILIARYOS_PKGD_MANIFEST_H
#include<gui/desktop-entry.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/types.h>

#define PKGD_MANIFEST_VERSION 1
#define PKGD_FRAMEWORK_VERSION 1
#define PKGD_CONFIG_MAX 16
#define PKGD_ACTIVITY_MAX 32
#define PKGD_SERVICE_MAX 16
#define PKGD_RECEIVER_MAX 32
#define PKGD_PERMISSION_MAX 64
#define PKGD_PERMISSION_GROUP_MAX 64
#define PKGD_PERMISSION_NAME_MAX 160
#define PKGD_PERMISSION_TABLE "/kifs/share/auxiliaryos/security/permissions"
#define PKGD_PRIVAPP_PERMISSIONS "/kifs/share/auxiliaryos/security/privapp-permissions"
#define PKGD_PERMISSION_GROUPS "/kifs/share/auxiliaryos/security/permission-groups"
#define PKGD_PATH_MAX 256
#define PKGD_PATH_DEPTH_MAX 8
#define PKGD_ACTIVITY_ID_MAX 128
#define PKGD_COMPONENT_MAX 256
#define PKGD_LABEL_MAX 128
#define PKGD_DISPLAY_TYPE_MAX 9
#define PKGD_LAUNCH_ARGUMENT_MAX 8U
#define PKGD_RUNTIME_KIND_MAX 16
#define PKGD_RUNTIME_ENGINE_MAX 32
#define PKGD_NATIVE_LIB_MAX 16U
#define PKGD_FILTER_ACTION_MAX 160
#define PKGD_FILTER_CATEGORY_MAX 160
#define PKGD_FILTER_MIME_MAX 128
#define PKGD_FILTER_SCHEME_MAX 32
#define PKGD_FILTER_HOST_MAX 128
#define PKGD_FILTER_PATH_MAX 256
#define PKGD_INSTANCE_LIMIT_MIN 1U
#define PKGD_INSTANCE_LIMIT_MAX 8U

typedef enum pkgd_config_type{
	PKGD_CONFIG_NONE,
	PKGD_CONFIG_APP,
	PKGD_CONFIG_ICON_THEME,
	PKGD_CONFIG_THEME,
	PKGD_CONFIG_TZDATA,
}pkgd_config_type;

typedef struct pkgd_config{
	pkgd_config_type type;
	char entry[PKGD_PATH_MAX];
	char launcher[PKGD_PATH_MAX];
	char activities[PKGD_ACTIVITY_MAX][PKGD_PATH_MAX];
	size_t activity_count;
}pkgd_config;

/* An option that another package may launch the activity with. */
typedef struct pkgd_launch_argument{
	char name[32];
	/* What follows it: "none", "text", "path" or "display", the display to open on. */
	char type[8];
}pkgd_launch_argument;

typedef struct pkgd_activity{
	char id[PKGD_ACTIVITY_ID_MAX];
	bool exported,launcher;
	char permission[PKGD_ACTIVITY_ID_MAX];
	char view[PKGD_PATH_MAX],css[PKGD_PATH_MAX],script[PKGD_PATH_MAX];
	char desktop_entry[PKGD_PATH_MAX];
	char launch_mode[32];
	int state_schema;
	double minimum_width,minimum_height,preferred_width,preferred_height;
	bool resizable;
	/* fullscreen is for system packages: such a window has no frame to close it by. */
	bool no_keyboard_focus,fullscreen;
	bool has_compatibility;
	double compatibility_width,compatibility_height;
	char compatibility_policy[16];
	char supported_types[PKGD_DISPLAY_TYPE_MAX][32];
	size_t supported_type_count;
	char filters_json[4096];
	pkgd_launch_argument launch_arguments[PKGD_LAUNCH_ARGUMENT_MAX];
	size_t launch_argument_count;
}pkgd_activity;

typedef struct pkgd_service_entry{
	char id[PKGD_ACTIVITY_ID_MAX],entry[PKGD_PATH_MAX];
	bool exported;
	char permission[PKGD_ACTIVITY_ID_MAX],activation[16];
	int idle_ms;
}pkgd_service_entry;

typedef struct pkgd_receiver{
	char name[PKGD_ACTIVITY_ID_MAX],script[PKGD_PATH_MAX],entry[PKGD_PATH_MAX];
	bool exported;
	char permission[PKGD_ACTIVITY_ID_MAX];
	int priority;
	char filters_json[4096];
}pkgd_receiver;

typedef enum pkgd_memory_class{
	PKGD_MEMORY_LOW,
	PKGD_MEMORY_NORMAL,
	PKGD_MEMORY_HIGH,
}pkgd_memory_class;

typedef struct pkgd_instance_policy{
	uint32_t revision;
	unsigned per_app_limit,system_task_limit;
	pkgd_memory_class memory_class;
}pkgd_instance_policy;

typedef struct pkgd_manifest_context{
	const char*signer;
	const char*permission_table;
	const char*privapp_permissions;
	const char*permission_groups;
	bool system_package;
	bool dangerous_approved;
}pkgd_manifest_context;

typedef struct pkgd_permission_grant{
	char name[PKGD_PERMISSION_NAME_MAX],level[16];
}pkgd_permission_grant;

typedef struct pkgd_permission_group{
	char name[PKGD_PERMISSION_NAME_MAX],level[16];
	char permissions[PKGD_PERMISSION_MAX][PKGD_PERMISSION_NAME_MAX];
	size_t permission_count;
}pkgd_permission_group;

typedef struct pkgd_manifest{
	int version,code,minimum_framework;
	char id[128],name[128],version_text[64],author[128];
	char description[512],url[512],icon[PKGD_PATH_MAX];
	char desktop_entry[PKGD_PATH_MAX];
	char runtime_kind[PKGD_RUNTIME_KIND_MAX];
	char runtime_engine[PKGD_RUNTIME_ENGINE_MAX];
	char native_libs[PKGD_NATIVE_LIB_MAX][PKGD_PATH_MAX];
	size_t native_lib_count;
	gui_desktop_entry desktop;
	gui_desktop_entry_name localized_labels[GUI_DESKTOP_ENTRY_NAMES_MAX];
	size_t localized_label_count;
	char permission_uses[PKGD_PERMISSION_MAX][PKGD_PERMISSION_NAME_MAX];
	char permission_declares[PKGD_PERMISSION_MAX][PKGD_PERMISSION_NAME_MAX];
	char permission_bus[PKGD_PERMISSION_MAX][PKGD_PERMISSION_NAME_MAX];
	char permission_groups[PKGD_PERMISSION_GROUP_MAX][PKGD_PERMISSION_NAME_MAX];
	size_t permission_use_count,permission_declare_count,permission_bus_count,
		permission_group_count;
	bool supports_multiple;
	bool car_supported;
	char car_activities[PKGD_ACTIVITY_MAX][PKGD_ACTIVITY_ID_MAX];
	size_t car_activity_count;
	char kiosk_entry[PKGD_ACTIVITY_ID_MAX];
	char kiosk_recovery[PKGD_COMPONENT_MAX];
	pkgd_activity activities[PKGD_ACTIVITY_MAX];
	size_t activity_count;
	pkgd_service_entry services[PKGD_SERVICE_MAX];
	size_t service_count;
	pkgd_receiver receivers[PKGD_RECEIVER_MAX];
	size_t receiver_count;
	pkgd_config configs[PKGD_CONFIG_MAX];
	size_t config_count;
}pkgd_manifest;

extern bool pkgd_path_valid(const char*path);
extern bool pkgd_identifier_valid(const char*text);
/* True when the name is a permission of the system. */
extern int pkgd_manifest_parse(pkgd_manifest*out,const char*json,size_t length);
extern int pkgd_manifest_parse_context(pkgd_manifest*out,const char*json,size_t length,
	const pkgd_manifest_context*context);
extern int pkgd_manifest_legacy_icon(pkgd_manifest*out,const char*xml,size_t length,const char*archive);
extern int pkgd_manifest_validate_paths(const pkgd_manifest*manifest);
extern int pkgd_permission_groups_read(const char*path,pkgd_permission_group*out,size_t*count);
extern int pkgd_permission_groups_max(void);
extern int pkgd_permission_grants(const pkgd_manifest*manifest,const pkgd_manifest_context*context,
	pkgd_permission_grant*out,size_t*count,int*policy_error);
extern const char*pkgd_config_type_name(pkgd_config_type type);
extern const char*pkgd_manifest_title(const pkgd_manifest*manifest,const char*locale);
extern int pkgd_instance_policy_init(
	pkgd_instance_policy*policy,uint64_t memory_bytes,uint32_t revision
);
#endif
