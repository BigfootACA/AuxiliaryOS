/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <ipcbus.h>
#include <sys/capability.h>

extern int modules_main(int argc, char **argv);
const char *ktool_name;

static int run(int expected, char **argv)
{
	int argc = 0;
	while (argv[argc])
		argc++;
	ktool_name = argv[0];
	int result = modules_main(argc, argv);
	if (result != expected)
		fprintf(stderr, "%s %s: expected %d, got %d\n",
			argv[0], argv[1], expected, result);
	return result != expected;
}

#define COMMAND(status, ...) run(status, (char *[]){__VA_ARGS__, NULL})

static int check_capability(void)
{
	struct __user_cap_header_struct header = {
		.version = _LINUX_CAPABILITY_VERSION_3
	};
	struct __user_cap_data_struct caps[2];
	ipcbus_result reply = {0};
	if (capget(&header, caps) < 0)
		return 1;
	caps[0].effective &= ~(1U << CAP_SYS_MODULE);
	if (capset(&header, caps) < 0)
		return 1;
	int bus = ipcbus_create();
	if (bus < 0)
		return 1;
	/* An empty request cannot change the registry. Check authorization
	 * before argument decoding, even for a system subject with DAC_OVERRIDE. */
	int rc = ipcbus_call_method(bus, "/system/device/modules", "Load", NULL, &reply);
	int error = rc < 0 ? errno : -reply.status;
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return error != EPERM;
}

int main(void)
{
	int failed = COMMAND(0, "modprobe", "module-user");
	failed |= COMMAND(1, "rmmod", "module-base");
	failed |= COMMAND(0, "rmmod", "module-user");
	failed |= COMMAND(0, "rmmod", "module-base");
	char *targets[][2] = {
		{"insmod", "/lib/modules/module-base.ko"},
		{"modprobe", "module-base"},
		{"modprobe", "of:NtestT<NULL>Cauxiliary,module-test"}
	};
	for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
		failed |= COMMAND(1, targets[i][0], targets[i][1], "label=bad");
		failed |= COMMAND(0, targets[i][0], targets[i][1],
				  "module_test_data=23", "enabled=y", "label=module");
		failed |= COMMAND(0, "rmmod", "module-base");
	}
	failed |= COMMAND(1, "insmod", "/lib/modules/module-missing.ko");
	failed |= COMMAND(1, "rmmod", "e100");
	failed |= check_capability();
	puts(failed ? "FAIL: managed module commands" :
		      "PASS: managed module commands");
	return failed;
}
