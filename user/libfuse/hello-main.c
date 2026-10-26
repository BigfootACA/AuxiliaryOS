/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fuse3/fuse.h>
extern const struct fuse_operations fuse_hello_ops;
int main(int argc,char**argv){return fuse_main(argc,argv,&fuse_hello_ops,NULL);}
