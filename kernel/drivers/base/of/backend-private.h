/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _OF_BACKEND_PRIVATE_H
#define _OF_BACKEND_PRIVATE_H
#include<kernel/core/of-tree.h>
#include<kernel/core/initdata.h>

typedef struct of_backend_driver{
	of_backend backend;
	const char*name;
	int(*build)(of_tree*tree,bool fail);
	bool*fail_test;
}of_backend_driver;

#define REGISTER_OF_BACKEND(_name) INITDATA(of_backend_##_name,INITDATA_OF_BACKEND,&_name)
extern const of_backend_driver*of_backend_find(of_backend backend);
extern const of_backend_driver*of_backend_find_name(const char*name);
#endif
