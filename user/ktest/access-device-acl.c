#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <linux/posix_acl_xattr.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include "access.h"

extern void ktest_check(bool ok, const char *what);

static const uint8_t command[] = {0x80, 0x01, 0, 0, 0, 10, 0, 0, 1, 0x7b};
static const uint8_t answer[] = {0x80, 0x01, 0, 0, 0, 12, 0, 0, 0, 0, 0xaa, 0xbb};

struct device_acl_result {
	bool open_granted;
	bool property_granted;
	bool method_granted;
	bool open_read_denied;
	bool open_write_denied;
	bool property_denied;
	bool method_denied;
	bool existing_fd_usable;
};

static int set_grant(const char *path, bool grant)
{
	struct {
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entry[5];
	} acl = {
		.header = {POSIX_ACL_XATTR_VERSION},
		.entry = {
			{ACL_USER_OBJ, ACL_READ | ACL_WRITE, ACL_UNDEFINED_ID},
			{ACL_USER, grant ? ACL_READ | ACL_WRITE : 0, 1001},
			{ACL_GROUP_OBJ, 0, ACL_UNDEFINED_ID},
			{ACL_MASK, ACL_READ | ACL_WRITE, ACL_UNDEFINED_ID},
			{ACL_OTHER, 0, ACL_UNDEFINED_ID},
		},
	};

	return setxattr(path, "system.posix_acl_access", &acl, sizeof(acl), 0);
}

static int fixture_index(void)
{
	ipcbus_result result = {0};
	int64_t index = -1;
	int bus = ipcbus_create();

	if (bus < 0)
		return -1;
	if (!ipcbus_read_property(bus, "/kernel/test/device-acl", "Index", &result)) {
		if (!ipcbus_view_int(result.value, &index))
			index = -1;
		ipcbus_result_release(bus, &result);
	}
	ipcbus_destroy(bus);
	return index >= 0 && index < 4096 ? (int)index : -1;
}

static int read_property(int bus, const char *path)
{
	ipcbus_result result = {0};
	int status = ipcbus_read_property(bus, path, "State", &result);
	int error = status < 0 ? errno : 0;

	if (!status)
		ipcbus_result_release(bus, &result);
	return error;
}

static int call_command(int bus, const char *path)
{
	ipcbus_result result = {0};
	ipcbus_value *args = ipcbus_value_map();
	int status, error;

	if (!args || ipcbus_value_set(args, "Command",
				      ipcbus_value_blob(command, sizeof(command)))) {
		ipcbus_value_free(args);
		return ENOMEM;
	}
	status = ipcbus_call_method(bus, path, "Command", args, &result);
	error = status < 0 ? errno : result.status < 0 ? -result.status : 0;
	if (!status)
		ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	return error;
}

static bool rejected_open(const char *path, int flags)
{
	int fd = open(path, flags);

	if (fd >= 0) {
		close(fd);
		return false;
	}
	return errno == EACCES;
}

static void exercise_device(const char *node, const char *path,
			    int ready, int proceed, int output)
{
	struct device_acl_result result = {0};
	uint8_t received[sizeof(answer)];
	char signal = 'r';
	int bus, fd;

	if (setgroups(0, NULL) || setresgid(1001, 1001, 1001) ||
	    setresuid(1001, 1001, 1001))
		_exit(120);
	bus = ipcbus_create();
	fd = open(node, O_RDWR);
	result.open_granted = fd >= 0;
	if (bus >= 0) {
		result.property_granted = read_property(bus, path) == 0;
		result.method_granted = call_command(bus, path) == 0;
	}
	if (write(ready, &signal, 1) != 1 || read(proceed, &signal, 1) != 1)
		_exit(121);
	result.open_read_denied = rejected_open(node, O_RDONLY);
	result.open_write_denied = rejected_open(node, O_WRONLY);
	if (bus >= 0) {
		result.property_denied = read_property(bus, path) == EACCES;
		result.method_denied = call_command(bus, path) == EACCES;
	}
	if (fd >= 0) {
		result.existing_fd_usable = write(fd, command, sizeof(command)) == sizeof(command) &&
			read(fd, received, sizeof(received)) == sizeof(received) &&
			!memcmp(received, answer, sizeof(answer));
		close(fd);
	}
	if (bus >= 0)
		ipcbus_destroy(bus);
	if (write(output, &result, sizeof(result)) != sizeof(result))
		_exit(122);
	_exit(0);
}

static void test_device_acl(void)
{
	struct device_acl_result result = {0};
	char node[32], path[48], signal;
	int ready[2] = {-1, -1}, proceed[2] = {-1, -1}, output[2] = {-1, -1};
	int index = fixture_index(), status = 0;
	bool prepared = false, revoked = false, collected = false;
	pid_t child = -1;

	if (index < 0) {
		const char *requested = getenv("KTEST_ARG");

		if (requested && !strcmp(requested, "access-device-acl"))
			ktest_check(false, "the device ACL test fixture is present");
		else
			printf("  skip: device ACL fixture is not enabled\n");
		return;
	}
	snprintf(node, sizeof(node), "/dev/tpm%d", index);
	snprintf(path, sizeof(path), "/kernel/tpm/%d", index);
	if (set_grant(node, true) || pipe(ready) || pipe(proceed) || pipe(output))
		goto out;
	child = fork();
	if (child < 0)
		goto out;
	if (!child) {
		close(ready[0]);
		close(proceed[1]);
		close(output[0]);
		exercise_device(node, path, ready[1], proceed[0], output[1]);
	}
	close(ready[1]); ready[1] = -1;
	close(proceed[0]); proceed[0] = -1;
	close(output[1]); output[1] = -1;
	prepared = read(ready[0], &signal, 1) == 1;
	if (prepared)
		revoked = set_grant(node, false) == 0;
	if (prepared && write(proceed[1], "x", 1) == 1)
		collected = read(output[0], &result, sizeof(result)) == sizeof(result);
	close(proceed[1]); proceed[1] = -1;
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
		collected = false;
	child = -1;
out:
	(void)removexattr(node, "system.posix_acl_access");
	(void)chmod(node, 0660);
	for (unsigned int index = 0; index < 2; index++) {
		if (ready[index] >= 0) close(ready[index]);
		if (proceed[index] >= 0) close(proceed[index]);
		if (output[index] >= 0) close(output[index]);
	}
	if (child > 0)
		(void)waitpid(child, &status, 0);
	ktest_check(prepared && revoked && collected, "prepare and revoke a device ACL grant");
	ktest_check(result.open_granted, "a granted user opens the device");
	ktest_check(result.property_granted, "the same grant permits the device property");
	ktest_check(result.method_granted, "the same grant permits the device method");
	ktest_check(result.open_read_denied, "revocation denies new device reads");
	ktest_check(result.open_write_denied, "revocation denies new device writes");
	ktest_check(result.property_denied, "revocation denies the device property");
	ktest_check(result.method_denied, "revocation denies the device method");
	ktest_check(result.existing_fd_usable, "an existing device fd survives DAC revocation");
}
KTEST_ACCESS(device_acl, "access-device-acl", test_device_acl);
