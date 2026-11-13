/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef TOOLBOX_BUGREPORT_FILE_H
#define TOOLBOX_BUGREPORT_FILE_H

int bugreport_open_temp(int dirfd,const char*name);
int bugreport_open_output(const char*path);
int bugreport_unlink_output(const char*path);
int bugreport_create_default_output(char**path);

#endif
