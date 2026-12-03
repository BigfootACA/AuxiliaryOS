/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef TOOLBOX_BUGREPORT_FILE_H
#define TOOLBOX_BUGREPORT_FILE_H

#include<stdbool.h>

int bugreport_open_temp(int dirfd,const char*name);
typedef struct bugreport_output{
	int fd,dirfd;
	char *name, *target;
}bugreport_output;
int bugreport_open_parent(const char*path,char**copy,char**name);
int bugreport_open_output_at(int dirfd,const char*name,bugreport_output*out);
int bugreport_open_output(const char*path,bugreport_output*out);
int bugreport_cleanup_output(const char *path);
#define BUGREPORT_STORE_TEMP ".report.pending"
#define BUGREPORT_ARCHIVE_TEMP ".aux-bugreport.pending"
int bugreport_open_archive(const char *path, bugreport_output *out);
int bugreport_close_output(bugreport_output*out,bool remove);
int bugreport_create_default_output(char **path, bugreport_output *out, bool archive);

/* Compatibility entry points used by the mainline collector. */
int bugreport_open_output_legacy(const char *path);
int bugreport_unlink_output_legacy(const char *path);
int bugreport_create_default_output_legacy(char **path);

#endif
