/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERD_INTERNAL_H
#define USERD_INTERNAL_H
#include"catalog.h"
extern int user_catalog_valid(const struct user_catalog*c);
extern int user_catalog_add(struct user_catalog*c,uint32_t parent,const char*label);
extern int user_uid_available(uint32_t uid);
extern int user_store_commit(struct user_store*s,uint64_t expect,struct user_catalog*next);
#endif
