/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <string.h>
#include <kernel/security/security.h>

void security_cred_abort(struct security_cred *cred)
{
	security_cred_free(cred);
	security_blob_free(cred->security);
	cred->security = NULL;
}

int security_cred_duplicate(struct security_cred *next,
	const struct security_cred *old)
{
	int result = security_blob_alloc(SECURITY_BLOB_CRED, &next->security);
	if (result) return result;
	result = security_cred_prepare(next, old);
	if (result) security_cred_abort(next);
	return result;
}

void security_cred_commit(struct task *task, struct security_cred *cred)
{
	struct security_cred old = security_cred_read(task);
	security_cred_install(task, cred);
	task->cred_security = cred->security;
	cred->security = NULL;
	security_cred_abort(&old);
}
