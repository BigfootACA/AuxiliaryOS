/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PKGD_MANIFEST_H
#define AUXILIARYOS_PKGD_MANIFEST_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/types.h>

#define PKGD_MANIFEST_VERSION 1
#define PKGD_CONFIG_MAX 16
#define PKGD_ACTIVITY_MAX 32
#define PKGD_PATH_MAX 256
#define PKGD_PATH_DEPTH_MAX 8
#define PKGD_ACTIVITY_ID_MAX 128

typedef enum pkgd_config_type{
	PKGD_CONFIG_NONE,
	PKGD_CONFIG_APP,
	PKGD_CONFIG_ICON_THEME,
	PKGD_CONFIG_THEME,
}pkgd_config_type;

typedef struct pkgd_config{
	pkgd_config_type type;
	char entry[PKGD_PATH_MAX];
	char launcher[PKGD_PATH_MAX];
	char activities[PKGD_ACTIVITY_MAX][PKGD_PATH_MAX];
	size_t activity_count;
}pkgd_config;

typedef struct pkgd_manifest{
	int version,code;
	char id[128],name[128],version_text[64],author[128];
	char description[512],url[512],icon[PKGD_PATH_MAX];
	pkgd_config configs[PKGD_CONFIG_MAX];
	size_t config_count;
}pkgd_manifest;

extern bool pkgd_path_valid(const char*path);
extern bool pkgd_identifier_valid(const char*text);
extern int pkgd_manifest_parse(pkgd_manifest*out,const char*json,size_t length);
extern int pkgd_manifest_legacy_icon(pkgd_manifest*out,const char*xml,size_t length,const char*archive);
extern int pkgd_manifest_validate_paths(const pkgd_manifest*manifest);
extern const char*pkgd_config_type_name(pkgd_config_type type);
#endif
