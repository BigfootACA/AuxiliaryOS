/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PKGD_BUILTIN_H
#define AUXILIARYOS_PKGD_BUILTIN_H

#include <initdata.h>
#include <string.h>
#include <sys/types.h>

/* Disjoint from pkgd's persistent package allocator. */
#define PKGD_BUILTIN_UID_BASE 200000U
#define PKGD_BUILTIN_UID_END 201000U
#define PKGD_BLUETOOTH_GID 10001U

struct pkgd_builtin {
	char id[64];
	char executable[128];
	uid_t uid;
	gid_t groups[4];
	unsigned int ngroups;
};

static inline const struct pkgd_builtin *pkgd_builtin_find(const char *id)
{
	if (!id)
		return NULL;
	USER_INITDATA_FOREACH(USER_INITDATA_PKGD_APP, item) {
		const struct pkgd_builtin *app = item->value;

		if (!strcmp(id, app->id))
			return app;
	}
	return NULL;
}

#endif
