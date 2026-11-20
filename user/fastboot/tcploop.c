/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ipcbus.h>
#include "install.h"

int main(int argc, char **argv)
{
	int port = 5554, bus, error;
	if (argc > 2) {
		fprintf(stderr, "Usage: %s [PORT]\n", argv[0]);
		return 2;
	}
	if (argc == 2)
		port = atoi(argv[1]);
	if (port <= 0 || port > 65535)
		return 2;
	if ((bus = ipcbus_create()) < 0)
		return 1;
	error = install_tcp_loopback_server(bus, port, 0, NULL, NULL);
	ipcbus_destroy(bus);
	if (error) fprintf(stderr, "fastboot-tcploop: %s\n", strerror(error));
	return error ? 1 : 0;
}
