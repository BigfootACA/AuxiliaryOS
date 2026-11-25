/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VMCTL_H
#define VMCTL_H

#include <stdbool.h>
#include <stddef.h>

#define VMCTL_SERVICE_PATH "/system/vmmgrd"

struct vmctl_context {
	int bus;
	const char *service;
	bool json;
	int timeout_ms;
};

int vmctl_main(int argc, char **argv);
int vmctl_dispatch(struct vmctl_context *context, int argc, char **argv);

#endif
