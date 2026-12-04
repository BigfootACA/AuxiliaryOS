#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "access.h"

extern void ktest_check(bool ok, const char *what);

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

static ssize_t read_policy(char *buffer, size_t capacity)
{
	ssize_t used = 0;
	int fd = open("/etc/security/devices", O_RDONLY);

	if (fd < 0)
		return -1;
	while ((size_t)used < capacity) {
		ssize_t count = read(fd, buffer + used, capacity - used);

		if (count < 0) {
			close(fd);
			return -1;
		}
		if (!count)
			break;
		used += count;
	}
	close(fd);
	return used;
}

static int load_policy(int bus, const void *data, size_t length)
{
	ipcbus_result result = {0};
	ipcbus_value *args = ipcbus_value_map();
	int status, error;

	if (!args || ipcbus_value_set(args, "Data", ipcbus_value_blob(data, length))) {
		ipcbus_value_free(args);
		return ENOMEM;
	}
	status = ipcbus_call_method(bus, "/kernel/security/Devices", "Load", args, &result);
	error = status < 0 ? errno : result.status < 0 ? -result.status : 0;
	if (!status)
		ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	return error;
}

static int property_access_as(uid_t uid, gid_t gid, const char *path)
{
	int status = 0;
	pid_t child = fork();

	if (child < 0)
		return -1;
	if (!child) {
		ipcbus_result result = {0};
		int bus, error;

		if (setgroups(0, NULL) || setresgid(gid, gid, gid) ||
		    setresuid(uid, uid, uid))
			_exit(2);
		bus = ipcbus_create();
		if (bus < 0)
			_exit(2);
		error = ipcbus_read_property(bus, path, "State", &result) < 0 ? errno : 0;
		if (!error)
			ipcbus_result_release(bus, &result);
		ipcbus_destroy(bus);
		_exit(!error ? 0 : error == EACCES ? 1 : 2);
	}
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

static bool list_has_label(int bus, const char *property, const char *list,
			   const char *path, const char *label)
{
	ipcbus_result result = {0};
	ipcbus_value *root = NULL;
	bool found = false;

	if (ipcbus_read_property(bus, "/kernel/security/Devices", property, &result)) {
		printf("  device policy property %s returned %s\n", property, strerror(errno));
		return false;
	}
	root = ipcbus_value_from_view(result.value);
	const ipcbus_value *rules = root ? ipcbus_value_get(root, list) : NULL;

	for (size_t i = 0; rules && i < ipcbus_value_count(rules); i++) {
		const ipcbus_value *rule = ipcbus_value_at(rules, i);
		const ipcbus_value *rule_path = ipcbus_value_get(rule, "path");
		const ipcbus_value *rule_label = ipcbus_value_get(rule, "label");
		size_t path_length = 0, label_length = 0;
		const char *path_value = ipcbus_value_as_string(rule_path, &path_length);
		const char *label_value = ipcbus_value_as_string(rule_label, &label_length);

		if (!path_value || !label_value || path_length != strlen(path) ||
		    label_length != strlen(label))
			continue;
		if (!memcmp(path_value, path, path_length) &&
		    !memcmp(label_value, label, label_length)) {
			found = true;
			break;
		}
	}
	if (!found)
		printf("  device policy property %s lacked %s with label %s\n",
		       property, path, label);
	ipcbus_value_free(root);
	ipcbus_result_release(bus, &result);
	return found;
}

static void test_device_policy(void)
{
	static const char locked_policy[] = "/dev/tpm* 0600 0 0 tpm_locked_t tpm\n";
	static const char invalid_policy[] = "/dev/tpm* 0600 0 0\n";
	char node[32], *policy = NULL;
	struct stat st;
	int index = fixture_index(), bus = -1;
	ssize_t length;
	bool loaded = false, applied = false, labelled = false;
	bool rejected = false, restored = false;
	bool denied = false, permitted = false;
	int error;
	char path[48];

	if (index < 0) {
		const char *requested = getenv("KTEST_ARG");

		if (requested && !strcmp(requested, "access-device-policy"))
			ktest_check(false, "the device policy test fixture is present");
		else
			printf("  skip: device policy fixture is not enabled\n");
		return;
	}
	snprintf(node, sizeof(node), "/dev/tpm%d", index);
	snprintf(path, sizeof(path), "/kernel/tpm/%d", index);
	policy = malloc(65536);
	if (!policy)
		goto out;
	length = read_policy(policy, 65536);
	bus = ipcbus_create();
	ktest_check(length > 0 && bus >= 0, "the device policy and control bus are available");
	if (length <= 0 || bus < 0)
		goto out;
	error = load_policy(bus, policy, length);
	loaded = error == 0;
	if (!loaded)
		printf("  compiled device policy load returned %s\n", strerror(error));
	applied = !stat(node, &st) && (st.st_mode & 07777) == 0660;
	ktest_check(loaded, "load the compiled device policy");
	ktest_check(applied, "the compiled device policy sets the TPM mode");
	ktest_check(list_has_label(bus, "Rules", "rules", "/dev/tpm*", "tpm_device_t"),
		    "the compiled policy contains the TPM label");
	ktest_check(list_has_label(bus, "Devices", "devices", node, "tpm_device_t"),
		    "the TPM node carries the compiled policy label");

	loaded = load_policy(bus, locked_policy, sizeof(locked_policy) - 1) == 0;
	applied = !stat(node, &st) && (st.st_mode & 07777) == 0600;
	labelled = list_has_label(bus, "Rules", "rules", "/dev/tpm*", "tpm_locked_t");
	labelled = labelled && list_has_label(bus, "Devices", "devices", node, "tpm_locked_t");
	denied = property_access_as(1001, 0, path) == 1;
	ktest_check(loaded && applied && labelled && denied,
		    "a live policy replaces permissions, labels and ipcbus access");

	rejected = load_policy(bus, invalid_policy, sizeof(invalid_policy) - 1) == EINVAL;
	rejected = rejected && !stat(node, &st) && (st.st_mode & 07777) == 0600;
	ktest_check(rejected, "an invalid policy leaves the active policy unchanged");

	restored = load_policy(bus, policy, length) == 0;
	restored = restored && !stat(node, &st) && (st.st_mode & 07777) == 0660;
	permitted = property_access_as(1001, 0, path) == 0;
	ktest_check(restored && permitted,
		    "reloading the default policy restores device and ipcbus access");
out:
	if (bus >= 0)
		ipcbus_destroy(bus);
	free(policy);
}
KTEST_ACCESS(device_policy, "access-device-policy", test_device_policy);
