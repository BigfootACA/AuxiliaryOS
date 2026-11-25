/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_CONFD_SAVEDSTATE_H
#define AUXILIARYOS_CONFD_SAVEDSTATE_H

#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

#define CONFD_SAVED_STATE_MAX_PAYLOAD (32U*1024U)
#define CONFD_SAVED_STATE_MAX_DEPTH 8U
#define CONFD_SAVED_STATE_MAX_NODES 512U
#define CONFD_SAVED_STATE_MAX_CONTAINER 64U
#define CONFD_SAVED_STATE_MAX_KEY 64U
#define CONFD_SAVED_STATE_MAX_STRING 4096U

typedef struct confd_saved_state_key{
	uint64_t user;
	uint64_t app;
	uint64_t task;
	uint64_t activity;
}confd_saved_state_key;

typedef struct confd_saved_state_record confd_saved_state_record;
typedef struct confd_saved_state_store{
	char*path;
	confd_saved_state_record*records;
}confd_saved_state_store;

extern int confd_saved_state_init(confd_saved_state_store*store,const char*path);
extern void confd_saved_state_fini(confd_saved_state_store*store);
extern int confd_saved_state_bind(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	int64_t schema,uint64_t generation,uint64_t runtime_epoch,
	uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision
);
extern int confd_saved_state_arm(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	uint64_t runtime_epoch,uint64_t command,uint64_t bus,uid_t uid,pid_t tgid,
	uint64_t*revision
);
extern int confd_saved_state_cancel(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	uint64_t runtime_epoch,uint64_t command,uint64_t bus,uid_t uid,pid_t tgid,
	uint64_t*revision
);
extern int confd_saved_state_commit(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	uint64_t runtime_epoch,uint64_t command,uint64_t expected_revision,
	int64_t schema,ipcbus_view payload,uint64_t bus,uid_t uid,pid_t tgid,
	uint64_t*revision
);
extern int confd_saved_state_read(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	uint64_t runtime_epoch,uint64_t bus,uid_t uid,pid_t tgid,
	int64_t*schema,uint64_t*generation,uint64_t*revision,ipcbus_value**payload
);
extern int confd_saved_state_revoke(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	uint64_t runtime_epoch,uint64_t bus,uid_t uid,pid_t tgid,
	uint64_t*revision
);
extern int confd_saved_state_drop(
	confd_saved_state_store*store,const confd_saved_state_key*key,
	uint64_t runtime_epoch,uint64_t bus,uid_t uid,pid_t tgid
);
extern int confd_saved_state_validate(ipcbus_view payload);

#endif
