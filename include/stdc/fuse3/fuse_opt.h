/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_FUSE_OPT_H
#define AUX_FUSE_OPT_H
#include<fuse3/fuse_common.h>
struct fuse_opt{const char*templ;unsigned long offset;int value;};
typedef int(*fuse_opt_proc_t)(void*data,const char*arg,int key,struct fuse_args*outargs);
#define FUSE_OPT_END {NULL,0,0}
#define FUSE_OPT_KEY(templ,key) {templ,(unsigned long)-1,key}
#define FUSE_OPT_KEY_OPT -1
#define FUSE_OPT_KEY_NONOPT -2
#define FUSE_OPT_KEY_KEEP -3
#define FUSE_OPT_KEY_DISCARD -4
extern int fuse_opt_parse(struct fuse_args*args,void*data,const struct fuse_opt*opts,fuse_opt_proc_t proc);
extern int fuse_opt_add_opt(char**opts,const char*opt);
extern int fuse_opt_match(const struct fuse_opt*opts,const char*opt);
#endif
