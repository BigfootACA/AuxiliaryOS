/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef CONFD_SECRET_H
#define CONFD_SECRET_H
#include"confd.h"
#include"secret-crypto.h"

struct confd_secrets;
typedef struct confd_secret_method{
	struct confd_secrets*store;
	const char*name;
}confd_secret_method;

#define CONFD_SECRET_TAG_ATTEMPTS 5U
#define CONFD_SECRET_PATH_ATTEMPTS 16U
#define CONFD_SECRET_UID_SLOTS 8U
#define CONFD_SECRET_FRESH_SLOTS 8U
#define CONFD_SECRET_FLOOD_ATTEMPTS 128U
#define CONFD_SECRET_UID_FLOOD_ATTEMPTS 64U
#define CONFD_SECRET_SLOTS (2U*CONFD_SECRET_FLOOD_ATTEMPTS)
#define CONFD_SECRET_RATES CONFD_SECRET_SLOTS
#define CONFD_SECRET_PATHS CONFD_SECRET_SLOTS

#ifdef CONFD_SECRET_TEST
extern unsigned confd_secret_hash_calls;
extern unsigned confd_secret_root_reuse_slots;
#endif

typedef struct confd_secret_rate{
	uint64_t window;
	uint32_t uid;
	unsigned attempts;
	char name[CONF_PATH_MAX];
	char tag[CONF_SECRET_TAG_MAX];
}confd_secret_rate;

typedef struct confd_secret_path{
	uint64_t window;
	uint32_t uid;
	unsigned attempts;
	char name[CONF_PATH_MAX];
}confd_secret_path;

typedef struct confd_secret_flood{
	uint32_t uid;
	unsigned attempts;
}confd_secret_flood;

typedef struct confd_secrets{
	char*file,*key;
	int error;
	uint64_t flood_window;
	unsigned flood_attempts;
	unsigned flood_count;
	unsigned flood_capacity;
	confd_secret_rate*rates;
	confd_secret_path*paths;
	confd_secret_flood*floods;
	bool migration_pending;
	/* Open on RAM-backed files: secrets are lost at reboot. */
	bool volatile_store;
	int bus,volatile_prop,error_prop;
	/* What the Error property reads. */
	int published_error;
	unsigned unsaved_sent;
	confd_secret_method methods[14];
}confd_secrets;

extern void confd_secret_clear(confd_secrets*s);
extern void confd_secret_fini(confd_secrets*s);
extern int confd_secret_register(int bus,confd_secrets*s,confd_store*store);
extern int confd_secret_migrate(confd_store*store,confd_store*next);
#endif
