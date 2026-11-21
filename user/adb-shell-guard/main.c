/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <adb/service.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/capability.h>
#include <sys/prctl.h>
#include <unistd.h>

#define ADB_GUARD_CAP_LAST 40U

struct adb_guard_credentials {
	uid_t uid, euid, suid;
	gid_t gid, egid, sgid;
	int groups;
	uint64_t permitted, effective, inheritable;
	uint64_t bounding, ambient;
	int keep_caps, securebits, no_new_privs;
};

static bool adb_guard_credentials_valid(
	const struct adb_guard_credentials *c)
{
	return c && c->uid == ADB_SHELL_UID && c->euid == ADB_SHELL_UID &&
		c->suid == ADB_SHELL_UID && c->gid == ADB_SHELL_GID &&
		c->egid == ADB_SHELL_GID && c->sgid == ADB_SHELL_GID &&
		c->groups == 0 && !c->permitted && !c->effective &&
		!c->inheritable && !c->bounding && !c->ambient &&
		!c->keep_caps && !c->securebits && c->no_new_privs == 1;
}

static bool adb_guard_credentials_snapshot(
	struct adb_guard_credentials *c)
{
	struct __user_cap_header_struct header = {
		.version = _LINUX_CAPABILITY_VERSION_3,
		.pid = 0,
	};
	struct __user_cap_data_struct data[2] = { 0 };
	int groups, value;

	if (!c || getresuid(&c->uid, &c->euid, &c->suid) ||
		getresgid(&c->gid, &c->egid, &c->sgid))
		return false;
	groups = getgroups(0, NULL);
	if (groups < 0 || capget(&header, data))
		return false;
	c->groups = groups;
	c->permitted = data[0].permitted |
		((uint64_t)data[1].permitted << 32);
	c->effective = data[0].effective |
		((uint64_t)data[1].effective << 32);
	c->inheritable = data[0].inheritable |
		((uint64_t)data[1].inheritable << 32);
	c->bounding = c->ambient = 0;
	for (unsigned int cap = 0; cap <= ADB_GUARD_CAP_LAST; cap++) {
		value = prctl(PR_CAPBSET_READ, cap, 0, 0, 0);
		if (value < 0)
			return false;
		if (value)
			c->bounding |= 1ULL << cap;
		value = prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET,
				      cap, 0, 0);
		if (value < 0)
			return false;
		if (value)
			c->ambient |= 1ULL << cap;
	}
	c->keep_caps = prctl(PR_GET_KEEPCAPS, 0, 0, 0, 0);
	c->securebits = prctl(PR_GET_SECUREBITS, 0, 0, 0, 0);
	c->no_new_privs = prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0);
	return c->keep_caps >= 0 && c->securebits >= 0 &&
		c->no_new_privs >= 0;
}

static int adb_guard_selftest(void)
{
	struct adb_guard_credentials good = {
		.uid = ADB_SHELL_UID, .euid = ADB_SHELL_UID,
		.suid = ADB_SHELL_UID, .gid = ADB_SHELL_GID,
		.egid = ADB_SHELL_GID, .sgid = ADB_SHELL_GID,
		.no_new_privs = 1,
	};
	struct adb_guard_credentials test;
	unsigned int passed = 0, failed = 0;

#define ADB_GUARD_REJECT(_field, _value) do { \
		test = good; \
		test._field = (_value); \
		if (adb_guard_credentials_valid(&test)) \
			failed++; \
		else \
			passed++; \
	} while (0)
	ADB_GUARD_REJECT(uid, 0);
	ADB_GUARD_REJECT(euid, 0);
	ADB_GUARD_REJECT(suid, 0);
	ADB_GUARD_REJECT(gid, 0);
	ADB_GUARD_REJECT(egid, 0);
	ADB_GUARD_REJECT(sgid, 0);
	ADB_GUARD_REJECT(groups, 1);
	ADB_GUARD_REJECT(permitted, 1);
	ADB_GUARD_REJECT(effective, 1);
	ADB_GUARD_REJECT(inheritable, 1);
	ADB_GUARD_REJECT(bounding, 1);
	ADB_GUARD_REJECT(ambient, 1);
	ADB_GUARD_REJECT(keep_caps, 1);
	ADB_GUARD_REJECT(securebits, 1);
	ADB_GUARD_REJECT(no_new_privs, 0);
#undef ADB_GUARD_REJECT
	if (!adb_guard_credentials_valid(&good))
		failed++;
	else
		passed++;
	printf("adb shell guard selftest: %u passed, %u failed\n",
	       passed, failed);
	return failed ? 1 : 0;
}

extern char **environ;

int main(int argc, char **argv)
{
	struct adb_guard_credentials credentials;

	if (argc == 2 && !strcmp(argv[1], "--selftest"))
		return adb_guard_selftest();
	if (argc < 3 || !adb_guard_credentials_snapshot(&credentials) ||
		!adb_guard_credentials_valid(&credentials))
		_exit(127);
	if (execve(argv[1], &argv[2], environ) < 0)
		_exit(127);
	_exit(127);
}
