// SPDX-License-Identifier: LGPL-3.0-or-later
#include "work-profile.h"
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern void ktest_check(bool ok, const char *what);

static bool quiet_state(struct user_store *s, uint32_t id, uint32_t parent,
			unsigned int quiet)
{
	const struct user_domain *d = user_catalog_find(&s->catalog, id);

	return d && d->parent == parent && d->quiet == quiet;
}

static bool denied_as_parent(struct user_store *s, uint32_t parent,
			     uint32_t work)
{
	uid_t uid = USER_UID_BASE + parent;
	uint64_t rev = s->catalog.rev;
	pid_t pid = fork();
	int status;

	if (!pid) {
		if (setgroups(0, NULL) || setresgid(uid, uid, uid) ||
		    setresuid(uid, uid, uid))
			_exit(2);
		_exit(user_store_quiet(s, rev, work, 0) != -EACCES ||
		      user_store_quiet(s, rev, work, 1) != -EACCES ||
		      user_store_remove(s, rev, parent) != -EACCES);
	}
	return pid > 0 && waitpid(pid, &status, 0) == pid &&
		WIFEXITED(status) && !WEXITSTATUS(status);
}

int test_work_profile(struct user_store *s, int var, int home,
		      uint32_t parent, uint32_t work)
{
	uint64_t rev = s->catalog.rev;
	uint32_t other, child;
	int r, metadata;

	ktest_check(user_store_remove(s, rev, parent) == -EBUSY &&
		    s->catalog.rev == rev,
		    "a work child prevents removal of its personal domain");
	ktest_check(denied_as_parent(s, parent, work),
		    "parent UID cannot administer work through inherited handles");
	ktest_check(user_store_quiet(s, rev, parent, 1) == -EINVAL &&
		    user_store_quiet(s, rev, work, 2) == -EINVAL &&
		    user_store_quiet(s, rev, 0, 0) == -ENOENT &&
		    user_store_quiet(s, rev - 1, work, 1) == -ESTALE &&
		    s->catalog.rev == rev,
		    "quiet rejects full domains, bad flags, missing IDs and stale writes");
	r = user_store_quiet(s, rev, work, 0);
	ktest_check(!r && s->catalog.rev == rev + 1,
		    "clearing quiet commits a new revision");
	if (r)
		return r;
	user_store_close(s);
	r = user_store_open(s, var, home, 0);
	ktest_check(!r && quiet_state(s, work, parent, 0) &&
		    quiet_state(s, parent, 0, 0) && s->catalog.rev == rev + 1,
		    "work resumes in the catalog across reopen");
	if (r)
		return r;
	rev = s->catalog.rev;
	ktest_check(!user_store_quiet(s, rev, work, 0) &&
		    s->catalog.rev == rev &&
		    user_store_quiet(s, rev - 1, work, 1) == -ESTALE &&
		    user_store_remove(s, rev, parent) == -EBUSY,
		    "unchanged quiet keeps its revision and its parent protected");

	/* Block replacement of the temporary catalog without touching the live file. */
	metadata = dup(s->metadata);
	if (metadata < 0)
		return -errno;
	if (mkdirat(metadata, "catalog.new", 0700)) {
		r = -errno;
		close(metadata);
		return r;
	}
	r = user_store_quiet(s, rev, work, 1);
	ktest_check(r < 0, "quiet propagates catalog write errors");
	if (unlinkat(metadata, "catalog.new", AT_REMOVEDIR)) {
		r = -errno;
		close(metadata);
		return r;
	}
	close(metadata);
	user_store_close(s);
	r = user_store_open(s, var, home, 0);
	ktest_check(!r && s->catalog.rev == rev && quiet_state(s, work, parent, 0),
		    "failed quiet write leaves the durable revision and state intact");
	if (r)
		return r;

	r = user_store_quiet(s, rev, work, 1);
	if (!r) {
		user_store_close(s);
		r = user_store_open(s, var, home, 0);
	}
	ktest_check(!r && s->catalog.rev == rev + 1 &&
		    quiet_state(s, work, parent, 1),
		    "quiet work state survives reopen without changing parent");
	if (r)
		return r;

	r = user_store_create(s, s->catalog.rev, 0, "Second parent", &other);
	if (!r)
		r = user_store_create(s, s->catalog.rev, other, "Work", &child);
	if (!r)
		r = user_store_quiet(s, s->catalog.rev, child, 0);
	ktest_check(!r && quiet_state(s, work, parent, 1) &&
		    quiet_state(s, child, other, 0),
		    "changing one work profile leaves another parent's work quiet");
	if (!r)
		r = user_store_remove(s, s->catalog.rev, child);
	if (!r)
		r = user_store_remove(s, s->catalog.rev, other);
	ktest_check(!r && !user_catalog_find(&s->catalog, other) &&
		    quiet_state(s, work, parent, 1),
		    "child-first removal permits deleting only its own parent");
	return r;
}
