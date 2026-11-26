// SPDX-License-Identifier: LGPL-3.0-or-later
#include "vmctl.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ipcbus.h>

static void usage(void)
{
	fputs("usage: vmctl [GLOBAL_OPTIONS] COMMAND\n"
	      "global options: --json --service PATH --timeout MS\n"
	      "  vmctl list\n"
	      "  vmctl create NAME KERNEL [CREATE_OPTIONS]\n"
	      "    CREATE_OPTIONS: --memory BYTES --cpus N --cmdline TEXT\n"
	      "      --serial pl011|ns16550 --console --hold --hold-ms 1..60000\n"
	      "  vmctl start INSTANCE|PATH [--timeout MS]\n"
	      "  vmctl stop INSTANCE|PATH [--timeout MS]\n"
	      "  vmctl console INSTANCE|PATH\n"
	      "exit status: 1 internal, 2 syntax, 3 timeout, 4 VM gone, 5 operation failure\n",
	      stderr);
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
