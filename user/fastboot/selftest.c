/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <ipcbus.h>
#include "bridge.h"
#include "install.h"
#include "testd.h"

#define TEST_PORT 5554
#define TEST_ADDRESS "10.0.2.15"
#define STATUS_PATH "/run/fastboot-selftest.status"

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

static bool wait_path(const char *path, unsigned tries)
{
	for (unsigned i = 0; i < tries; i++) {
		if (!access(path, F_OK))
			return true;
		usleep(100000);
	}
	return false;
}

static unsigned status_value(const char *path, const char *key)
{
	char line[128], needle[64];
	unsigned value = 0;
	FILE *file;
	if (snprintf(needle, sizeof(needle), "%s=", key) < 0 ||
	    !(file = fopen(path, "r")))
		return 0;
	while (fgets(line, sizeof(line), file))
		if (!strncmp(line, needle, strlen(needle)))
			value = (unsigned)strtoul(line + strlen(needle), NULL, 10);
	fclose(file);
	return value;
}

static int run_normal(void)
{
	char ready[256], done[256];
	pid_t pid;
	int bus, error, status = 0;
	unsigned downloads_ok, downloads_failed, flashes_ok, flashes_failed;
	unsigned erases_ok, commit_failed, committed;
	bool passed;
	snprintf(ready, sizeof(ready), "%s.ready", STATUS_PATH);
	snprintf(done, sizeof(done), "%s.done", STATUS_PATH);
	unlink(ready);
	unlink(done);
	unlink(STATUS_PATH);
	if ((pid = fork()) < 0)
		return 1;
	if (!pid) {
		int error = fastboot_test_daemon(INSTALL_MANIFEST_PATH, STATUS_PATH);
		_exit(error ? 1 : 0);
	}
	if (!wait_path(ready, 50)) {
		printf("fastboot-selftest: daemon did not claim the bridge\n");
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		return 1;
	}
	if ((bus = ipcbus_create()) < 0) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		return 1;
	}
	error = install_tcp_loopback_server(bus, TEST_PORT, 0, done,
					    TEST_ADDRESS);
	if (error)
		printf("fastboot-selftest: tcp server: %s\n", strerror(error));
	ipcbus_destroy(bus);
	for (unsigned i = 0; i < 50 && !waitpid(pid, &status, WNOHANG); i++)
		usleep(100000);
	if (!waitpid(pid, &status, WNOHANG)) {
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
	}
	downloads_ok = status_value(STATUS_PATH, "downloads_ok");
	downloads_failed = status_value(STATUS_PATH, "downloads_failed");
	flashes_ok = status_value(STATUS_PATH, "flashes_ok");
	flashes_failed = status_value(STATUS_PATH, "flashes_failed");
	erases_ok = status_value(STATUS_PATH, "erases_ok");
	commit_failed = status_value(STATUS_PATH, "commit_failed");
	committed = status_value(STATUS_PATH, "committed");
	passed = !error && WIFEXITED(status) && !WEXITSTATUS(status) &&
		!committed && downloads_failed >= 1 && flashes_ok >= 4 &&
		flashes_failed >= 2 && erases_ok >= 1 && commit_failed >= 1;
	printf("fastboot-selftest: %s downloads=%u failed=%u flashes=%u "
	       "failed=%u erases=%u commits=%u committed=%u\n",
	       passed ? "passed" : "FAILED", downloads_ok, downloads_failed,
	       flashes_ok, flashes_failed, erases_ok, commit_failed, committed);
	return passed ? 0 : 1;
}

static int run_formal(void)
{
	int bus, error;
	if ((bus = ipcbus_create()) < 0)
		return 1;
	error = install_tcp_loopback_server(bus, TEST_PORT, 0, NULL,
					    TEST_ADDRESS);
	ipcbus_destroy(bus);
	return error ? 1 : 0;
}

static int run_uid0_claim(void)
{
	ipcbus_result result = {0};
	int bus, error;
	if (getuid() != 0) {
		printf("fastboot-selftest: UID 0 claim test did not run as root\n");
		return 1;
	}
	if ((bus = ipcbus_create()) < 0)
		return 1;
	error = ipcbus_call_method(bus, FASTBOOT_BRIDGE_PATH, "Claim", NULL,
				   &result);
	if (error < 0)
		error = errno;
	else {
		error = result.status < 0 ? -result.status : 0;
		ipcbus_result_release(bus, &result);
	}
	ipcbus_destroy(bus);
	if (error == EACCES) {
		printf("fastboot-selftest: unauthorized UID 0 Claim rejected: EACCES\n");
		return 0;
	}
	if (!error)
		printf("fastboot-selftest: unauthorized UID 0 Claim accepted\n");
	else
		printf("fastboot-selftest: unauthorized UID 0 Claim returned %s\n",
		       strerror(error));
	return 1;
}

static int run_wire_daemon(void)
{
	char ready[256];
	pid_t pid;
	int bus, error, status = 0;
	ipcbus_result result = {0};
	snprintf(ready, sizeof(ready), "%s.ready", STATUS_PATH);
	unlink(ready);
	if ((pid = fork()) < 0)
		return 1;
	if (!pid) {
		int error = fastboot_test_daemon(INSTALL_MANIFEST_PATH, STATUS_PATH);
		_exit(error ? 1 : 0);
	}
	if (!wait_path(ready, 50)) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		return 1;
	}
	if ((bus = ipcbus_create()) < 0) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		return 1;
	}
	error = ipcbus_call_method(bus, "/test/usb/fastboot-wire", "Start", NULL,
				   &result);
	if (error < 0)
		error = errno;
	else {
		error = result.status < 0 ? -result.status : 0;
		ipcbus_result_release(bus, &result);
	}
	if (error) {
		printf("fastboot-selftest: wire start: %s\n", strerror(error));
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		ipcbus_destroy(bus);
		return 1;
	}
	waitpid(pid, &status, 0);
	memset(&result, 0, sizeof(result));
	error = ipcbus_call_method(bus, "/test/usb/fastboot-wire", "Stop", NULL,
				   &result);
	if (error < 0)
		error = errno;
	else
		error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
	ipcbus_destroy(bus);
	return !error && WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : 1;
}

int main(void)
{
	char mode[16];
	bool formal, wire_daemon, uid0_claim;
	int error;
	formal = cmdline_value(mode, sizeof(mode), "fastboot_selftest_mode") &&
		!strcmp(mode, "formal");
	wire_daemon = cmdline_value(mode, sizeof(mode), "fastboot_selftest_mode") &&
		!strcmp(mode, "wire-daemon");
	uid0_claim = cmdline_value(mode, sizeof(mode), "fastboot_selftest_mode") &&
		!strcmp(mode, "uid0-claim");
	if (uid0_claim) {
		error = run_uid0_claim();
		poweroff();
		return error;
	}
	for (unsigned i = 0; i < 300 && !if_nametoindex("eth0"); i++)
		usleep(100000);
	if (!set_address("eth0", TEST_ADDRESS)) {
		printf("fastboot-selftest: failed to configure eth0: %s\n",
		       strerror(errno));
		poweroff();
		return 1;
	}
	printf("fastboot-selftest: ready tcp=%u mode=%s\n", TEST_PORT,
	       formal ? "formal" : wire_daemon ? "wire-daemon" : "bridge");
	error = formal ? run_formal() : wire_daemon ? run_wire_daemon() :
		run_normal();
	poweroff();
	return error;
}
