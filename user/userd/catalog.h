/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERD_CATALOG_H
#define USERD_CATALOG_H
#include<stdint.h>

#define USER_DOMAIN_MAX 8
#define USER_SERIAL_MAX 8192
#define USER_LABEL_MAX 48
#define USER_UID_BASE 30000

enum domain_state { DOMAIN_CREATING=1, DOMAIN_READY, DOMAIN_DELETING };

struct user_domain{
	uint64_t ino;
	uint32_t id,parent,state,quiet;
	char label[USER_LABEL_MAX+1];
	unsigned char reserved[7];
};

struct user_catalog{
	uint64_t rev;
	uint32_t high,count;
	struct user_domain domains[USER_DOMAIN_MAX];
};

struct user_store{
	int metadata,homes;
	unsigned char instance[16];
	struct user_catalog catalog;
};

/* One offline writer. The two trusted parent fds are held by the caller. */
extern int user_store_open(struct user_store*s,int var,int home,int initialize);
extern void user_store_close(struct user_store*s);
extern int user_store_create(struct user_store*s,uint64_t expect,uint32_t parent,
	const char*label,uint32_t*id);
extern int user_store_remove(struct user_store*s,uint64_t expect,uint32_t id);
extern int user_store_domain_ready(struct user_store*s,uint32_t id);
extern int user_store_quiet(struct user_store*s,uint64_t expect,uint32_t id,int quiet);
extern const struct user_domain*user_catalog_find(const struct user_catalog*c,uint32_t id);
#endif
