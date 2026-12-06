/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_HELPER_H
#define AUXINSTALL_HELPER_H

#include <stddef.h>
#include <sys/types.h>

#define AUX_INSTALL_HELPER_MAX_FDS 16U

struct aux_install_helper_spec {
	const char *path;
	char *const *argv;
	char *const *envp;
	uid_t uid;
	gid_t gid;
	const int *fds;
	size_t fd_count;
};

/* The returned child has only spec->fds open and runs without new privileges. */
int aux_install_helper_spawn(const struct aux_install_helper_spec *spec,
	pid_t *pid);
int aux_install_helper_wait(pid_t pid, int *status);

#endif
