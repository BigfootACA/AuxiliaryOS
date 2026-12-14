/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <ipcbus.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define SMBIOS "/kernel/firmware/smbios"
#define JOURNAL "/kernel/uevent"
#define PROBE "/bin/firmware-access"
#define SERIAL "esysmgr-firmware-fixture"

static int expect(bool ok, const char *role, const char *member)
{
	printf("firmware-access: %s: %s %s\n", ok ? "pass" : "FAIL", role, member);
	return !ok;
}

static int exercise(const char *role, bool admin)
{
	ipcbus_result res = {0};
	int bus = ipcbus_create(), errors = 0, rc;
	int64_t seq = 0;
	if (bus < 0)
		return 1;
	rc = ipcbus_call_method(bus, "/system/device", "Firmware", NULL, &res);
	const char *serial = ipcbus_view_string(ipcbus_view_get(res.value, "serial"), NULL);
	int64_t bytes = 0;
	errors += expect(!rc && !res.status &&
			 ipcbus_view_int(ipcbus_view_get(res.value, "size"), &bytes) && bytes > 0 &&
			 !ipcbus_view_get(res.value, "table").at &&
			 (admin ? serial && !strcmp(serial, SERIAL) : !ipcbus_view_get(res.value, "serial").at),
			 role, "filtered Firmware");
	ipcbus_result_release(bus, &res);
	rc = ipcbus_read_property(bus, SMBIOS, "Table", &res);
	errors += expect(admin ? !rc && res.value.at : rc < 0 && errno == EACCES, role, "Table");
	ipcbus_result_release(bus, &res);
	rc = ipcbus_read_property(bus, JOURNAL, "Sequence", &res);
	int seq_error = rc < 0 ? errno : 0;
	errors += expect(!seq_error && ipcbus_view_int(res.value, &seq), role, "Sequence");
	ipcbus_result_release(bus, &res);

	ipcbus_value *args = ipcbus_value_map();
	ipcbus_value *page = ipcbus_value_map();
	if (!args || !page || ipcbus_value_set(args, "property", ipcbus_value_string("Table")) ||
	    ipcbus_value_set(page, "after", ipcbus_value_int(seq)) ||
	    ipcbus_value_set(page, "limit", ipcbus_value_int(1))) {
		errors++;
		goto done;
	}
	struct {
		const char *path, *name;
		const ipcbus_value *args;
		bool allowed;
	} calls[] = {
		{SMBIOS, "Show", NULL, admin}, {SMBIOS, "Snapshot", args, admin},
		{JOURNAL, "Replay", page, admin}, {SMBIOS, "ReadForSummary", NULL, false}
	};
	for (size_t i = 0; i < sizeof(calls) / sizeof(*calls); i++) {
		rc = ipcbus_call_method(bus, calls[i].path, calls[i].name, calls[i].args, &res);
		int error = rc < 0 ? errno : -res.status;
		errors += expect(calls[i].allowed ? !error && res.value.at : error == EACCES,
				 role, calls[i].name);
		ipcbus_result_release(bus, &res);
	}
done:
	ipcbus_result_release(bus, &res);
	ipcbus_value_free(args);
	ipcbus_value_free(page);
	ipcbus_destroy(bus);
	return errors != 0;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "admin"))
		return exercise("admin", true);
	if (argc != 1)
		return 1;
	int errors = exercise("service", false), status;
	pid_t child = fork();
	if (!child) {
		if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0))
			_exit(1);
		_exit(exercise("none", false));
	}
	if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
		errors++;
	child = fork();
	if (!child) {
		if (!prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0, 0, 0))
			execv(PROBE, (char *[]){PROBE, "admin", NULL});
		_exit(1);
	}
	if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
		errors++;
	return errors != 0;
}
