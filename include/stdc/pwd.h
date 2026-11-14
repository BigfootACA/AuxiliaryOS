/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _PWD_H
#define _PWD_H

#include<stddef.h>
#include<sys/types.h>

#ifdef __cplusplus
extern "C"{
#endif

struct passwd{
	char*pw_name;
	char*pw_passwd;
	uid_t pw_uid;
	gid_t pw_gid;
	char*pw_gecos;
	char*pw_dir;
	char*pw_shell;
};

extern int getpwuid_r(
	uid_t uid,struct passwd*pwd,char*buf,size_t buflen,
	struct passwd**result
);

#ifdef __cplusplus
}
#endif

#endif
