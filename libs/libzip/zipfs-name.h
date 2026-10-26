#ifndef LIBZIP_ZIPFS_NAME_H
#define LIBZIP_ZIPFS_NAME_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define ZIPFS_NAME_MAX 256U

extern bool zipfs_utf8_valid(const char*text,size_t length);
extern int zipfs_name_normalize(
	const char*name,size_t length,char*out,size_t capacity,bool*directory
);

#endif
