/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include "install.h"

#define TEST_PORT 5554
#define TEST_ADDRESS "10.0.2.15"

static bool link_up(const char *name)
{
	struct ifreq flags;
	bool ok;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return false;
	memset(&flags, 0, sizeof(flags));
	snprintf(flags.ifr_name, sizeof(flags.ifr_name), "%s", name);
	ok = !ioctl(fd, SIOCGIFFLAGS, &flags);
	flags.ifr_flags |= IFF_UP;
	ok = ok && !ioctl(fd, SIOCSIFFLAGS, &flags);
	close(fd);
	return ok;
}

static bool set_address(const char *name, const char *address)
{
	struct aux_ifaddrreq request;
	struct sockaddr_in in = { .sin_family = AF_INET };
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	bool ok;
	if (fd < 0) return false;
	memset(&request, 0, sizeof(request));
	snprintf(request.ifar_name, sizeof(request.ifar_name), "%s", name);
	inet_pton(AF_INET, address, &in.sin_addr);
	memcpy(&request.ifar_addr, &in, sizeof(in));
	in.sin_addr.s_addr |= htonl(0xff);
	memcpy(&request.ifar_broadaddr, &in, sizeof(in));
	inet_pton(AF_INET, "255.255.255.0", &in.sin_addr);
	memcpy(&request.ifar_netmask, &in, sizeof(in));
	ok = !ioctl(fd, AUX_SIOCAIFADDR, &request);
	close(fd);
	return ok && link_up(name);
}

static void poweroff(void)
{
	sync();
	(void)reboot(RB_POWER_OFF);
}

static bool cmdline_value(char *out, size_t length, const char *key)
{
	static char line[1024];
	char needle[64];
	int fd, used;
	ssize_t got;
	if (snprintf(needle, sizeof(needle), "%s=", key) < 0 ||
	    (fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC)) < 0)
		return false;
	got = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (got <= 0)
		return false;
	line[got] = 0;
	for (char *token = strtok(line, " \t\r\n"); token;
	     token = strtok(NULL, " \t\r\n")) {
		if (strncmp(token, needle, strlen(needle)))
			continue;
		used = snprintf(out, length, "%s", token + strlen(needle));
		return used >= 0 && (size_t)used < length;
	}
	return false;
}

int main(void)
{
	static install_state state;
	char mode[16];
	bool formal;
	int error;
	formal = cmdline_value(mode, sizeof(mode), "fastboot_selftest_mode") &&
		!strcmp(mode, "formal");
	for (unsigned i = 0; i < 300 && !if_nametoindex("eth0"); i++)
		usleep(100000);
	if (!set_address("eth0", TEST_ADDRESS)) {
		printf("fastboot-selftest: failed to configure eth0: %s\n",
		       strerror(errno));
		poweroff();
		return 1;
	}
	if ((error = install_init(&state, formal ? "" : INSTALL_MANIFEST_PATH,
				  !formal, true))) {
		printf("fastboot-selftest: manifest: %s\n", strerror(error));
		poweroff();
		return 1;
	}
	printf("fastboot-selftest: ready tcp=%u mode=%s\n", TEST_PORT,
	       formal ? "formal" : "shortcut");
	error = install_tcp_server(&state, TEST_PORT, 0);
	bool passed = !error && state.done &&
		(formal ? !state.committed && state.flashes_ok == 0 &&
		 state.commit_failed >= 1 :
		 state.committed && state.downloads_failed >= 1 &&
		 state.flashes_ok >= 4 && state.flashes_failed >= 2 &&
		 state.erases_ok >= 1 && state.commit_failed >= 1);
	printf("fastboot-selftest: %s downloads=%u failed=%u flashes=%u "
	       "failed=%u erases=%u commits=%u committed=%u\n",
	       passed ? "passed" : "FAILED",
	       state.downloads_ok, state.downloads_failed, state.flashes_ok,
	       state.flashes_failed, state.erases_ok, state.commit_failed,
	       state.committed);
	install_cleanup(&state);
	poweroff();
	return passed ? 0 : 1;
}
