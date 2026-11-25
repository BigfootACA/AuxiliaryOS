// SPDX-License-Identifier: LGPL-3.0-or-later
#include "vmctl.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ipcbus.h>

static void usage(void)
{
	fputs("usage: vmctl [--json] [--service PATH] [--timeout MS] COMMAND\n"
	      "  list\n"
	      "  create NAME KERNEL [--memory BYTES] [--cpus N] [--cmdline TEXT]\n"
	      "         [--serial pl011|ns16550] [--console] [--hold]\n"
	      "         [--hold-ms MS]\n"
	      "  start INSTANCE|PATH\n"
	      "  stop INSTANCE|PATH [--timeout MS]\n"
	      "  console INSTANCE|PATH\n", stderr);
}

int vmctl_main(int argc, char **argv)
{
	struct vmctl_context context = {
		.service = VMCTL_SERVICE_PATH,
		.timeout_ms = IPCBUS_DEFAULT_TIMEOUT_MS,
	};
	int bus, option = 1;

	while (option < argc && argv[option][0] == '-') {
		if (!strcmp(argv[option], "--json")) {
			context.json = true;
			option++;
		} else if (!strcmp(argv[option], "--service") && option + 1 < argc) {
			context.service = argv[option + 1];
			option += 2;
		} else if (!strcmp(argv[option], "--timeout") && option + 1 < argc) {
			char *end;
			long value = strtol(argv[option + 1], &end, 10);

			if (*end || value < 1 || value > 60000) {
				usage();
				return 2;
			}
			context.timeout_ms = (int)value;
			option += 2;
		} else if (!strcmp(argv[option], "--help") ||
			   !strcmp(argv[option], "-h")) {
			usage();
			return 0;
		} else {
			usage();
			return 2;
		}
	}
	if (option == argc) {
		usage();
		return 2;
	}
	bus = ipcbus_create();
	if (bus < 0) {
		fprintf(stderr, "vmctl: open ipcbus: %s\n", strerror(errno));
		return 1;
	}
	context.bus = bus;
	int result = vmctl_dispatch(&context, argc - option, argv + option);
	if (ipcbus_destroy(bus) < 0 && !result)
		result = 1;
	return result;
}

int main(int argc, char **argv)
{
	return vmctl_main(argc, argv);
}
