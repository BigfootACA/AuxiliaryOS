#ifndef AUXILIARYOS_USER_BOOT_ITEM_FORM_H
#define AUXILIARYOS_USER_BOOT_ITEM_FORM_H

#include "boot-item.h"

extern int boot_item_parse_region(const char*base,const char*size,boot_config_memory_region*region);
extern int boot_item_parse_region_end(const char*base,const char*end,boot_config_memory_region*region);
extern int boot_item_parse_option(const char*text,uint16_t*option);
extern int boot_item_parse_paths(const char*text,
	char paths[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX],size_t*count);

#endif
