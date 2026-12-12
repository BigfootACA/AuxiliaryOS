/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_IPC_ROLE_CREDS_H
#define KERNEL_TESTS_IPC_ROLE_CREDS_H
#include<string.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>

/*
 * The calling test task takes on the credentials of a kind of caller, so the
 * checks under test read them the way they do for any task.
 */
typedef struct role_creds_saved{
	uid_t uid,euid,suid;
	uint64_t effective,permitted;
	uint8_t role;
	char unit[64];
}role_creds_saved;

static inline void role_creds_enter(role_creds_saved*saved,uint8_t role,
	const char*unit,uid_t uid,uid_t euid,uint64_t caps){
	task*t=task_current();
	*saved=(role_creds_saved){.uid=t->uid,.euid=t->euid,.suid=t->suid,
		.effective=t->cap_effective,.permitted=t->cap_permitted,.role=t->aux_role};
	strlcpy(saved->unit,t->aux_role_unit,sizeof(saved->unit));
	t->uid=uid;t->euid=euid;t->suid=euid;
	t->cap_effective=t->cap_permitted=caps;
	t->aux_role=role;
	strlcpy(t->aux_role_unit,unit?unit:"",sizeof(t->aux_role_unit));
}

static inline void role_creds_leave(const role_creds_saved*saved){
	task*t=task_current();
	t->uid=saved->uid;t->euid=saved->euid;t->suid=saved->suid;
	t->cap_effective=saved->effective;t->cap_permitted=saved->permitted;
	t->aux_role=saved->role;
	strlcpy(t->aux_role_unit,saved->unit,sizeof(t->aux_role_unit));
}

/* The caller kinds every full root check is held against. */
enum role_creds_kind{
	ROLE_CREDS_ADMIN_ROOT,
	ROLE_CREDS_NONE_ROOT,
	ROLE_CREDS_ADMIN_REAL_USER,
	ROLE_CREDS_ADMIN_EFFECTIVE_USER,
	ROLE_CREDS_SHELL,
	ROLE_CREDS_OTHER_SERVICE,
	ROLE_CREDS_ADMIN_NO_CAP,
	ROLE_CREDS_KINDS
};

static inline void role_creds_enter_kind(role_creds_saved*saved,
	enum role_creds_kind kind,unsigned cap){
	uint64_t no_cap=NS_CAP_FULL&~(1ULL<<cap);
	switch(kind){
		case ROLE_CREDS_ADMIN_ROOT:
			role_creds_enter(saved,AUX_ROLE_ADMIN,NULL,0,0,NS_CAP_FULL);break;
		case ROLE_CREDS_NONE_ROOT:
			role_creds_enter(saved,AUX_ROLE_NONE,NULL,0,0,NS_CAP_FULL);break;
		case ROLE_CREDS_ADMIN_REAL_USER:
			role_creds_enter(saved,AUX_ROLE_ADMIN,NULL,2000,0,NS_CAP_FULL);break;
		case ROLE_CREDS_ADMIN_EFFECTIVE_USER:
			role_creds_enter(saved,AUX_ROLE_ADMIN,NULL,0,2000,NS_CAP_FULL);break;
		case ROLE_CREDS_SHELL:
			role_creds_enter(saved,AUX_ROLE_NONE,NULL,2000,2000,0);break;
		case ROLE_CREDS_OTHER_SERVICE:
			role_creds_enter(saved,AUX_ROLE_SERVICE,"other-service",0,0,NS_CAP_FULL);break;
		default:
			role_creds_enter(saved,AUX_ROLE_ADMIN,NULL,0,0,no_cap);break;
	}
}
#endif
