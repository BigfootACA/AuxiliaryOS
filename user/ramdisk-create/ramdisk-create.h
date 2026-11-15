/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_RAMDISK_CREATE_H
#define AUXILIARYOS_USER_RAMDISK_CREATE_H

#include<stddef.h>
#include<stdint.h>

#define RAMDISK_CREATE_PATH_MAX 512U
#define RAMDISK_CREATE_ERROR_MAX 160U
#define RAMDISK_CREATE_SIZE_MAX (UINT64_C(1)<<30)
#define RAMDISK_CREATE_DEFAULT_PATH "/boot/ramdisk"
#define RAMDISK_CREATE_IMAGE_PATH "/boot/ramdisk.img"

typedef struct ramdisk_create_config{
	char image[RAMDISK_CREATE_PATH_MAX];
	char output[RAMDISK_CREATE_PATH_MAX];
	uint64_t size;
	bool use_image;
}ramdisk_create_config;

extern void ramdisk_create_config_init(ramdisk_create_config*config);
extern int ramdisk_create_set_path(
	ramdisk_create_config*config,const char*path,char*error,size_t length
);
extern int ramdisk_create_set_output(
	ramdisk_create_config*config,const char*path,char*error,size_t length
);
extern int ramdisk_create_set_size(
	ramdisk_create_config*config,const char*text,char*error,size_t length
);
extern int ramdisk_create_validate(
	const ramdisk_create_config*config,char*error,size_t length
);
extern int ramdisk_create_image(
	const ramdisk_create_config*config,char*error,size_t length
);
extern int ramdisk_create_create(
	const ramdisk_create_config*config,char*error,size_t length
);

#endif
