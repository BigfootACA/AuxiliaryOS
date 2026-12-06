/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/helper.h>
#include <auxinstall/host-api.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define AUXINSTALL_HELPER_TEST_UID 1000U
#define AUXINSTALL_HELPER_TEST_GID 1000U
#define AUXINSTALL_HELPER_TEST_ACTION 0x1000U

static unsigned parse_number(const char *text)
{
	char *end;
	unsigned long value;

	errno = 0;
	value = strtoul(text, &end, 10);
	return errno || *end || value > 0xffffffffUL ? 0 : (unsigned)value;
}

static int action_test(const struct aux_install_host_action_context *context)
{
	return context && context->service == (void *)0x1234 && context->item == 7 ?
		AUX_INSTALL_HOST_OK : AUX_INSTALL_HOST_E_STATE;
}

static int child_probe(int argc, char **argv)
{
	int kept, leaked;

	if (argc != 6)
		return 1;
	kept = (int)parse_number(argv[2]);
	leaked = (int)parse_number(argv[3]);
	if (getuid() != AUXINSTALL_HELPER_TEST_UID || geteuid() !=
		AUXINSTALL_HELPER_TEST_UID || getgid() != AUXINSTALL_HELPER_TEST_GID ||
		getegid() != AUXINSTALL_HELPER_TEST_GID ||
		prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1)
		return 2;
	if (fcntl(kept, F_GETFD) < 0 || fcntl(leaked, F_GETFD) >= 0 ||
		errno != EBADF)
		return 3;
	return 0;
}

int main(int argc, char **argv)
{
	struct aux_install_helper_spec spec;
	struct aux_install_host_action_registration registration = {
		.action = AUXINSTALL_HELPER_TEST_ACTION,
		.handler = action_test,
	};
	struct aux_install_host_action_context context = {
		.service = (void *)0x1234,
		.item = 7,
		.esp_dir_fd = -1,
		.target_partition_fd = -1,
	};
	char kept_text[24], leaked_text[24], uid_text[24], gid_text[24];
	char *child_argv[7];
	int fds[1], kept, leaked, status, error;
	pid_t child = -1;

	if (argc == 2 && !strcmp(argv[1], "--probe"))
		return child_probe(argc, argv);
	if (aux_install_host_action_register(&registration) ||
		!aux_install_host_action_registered(AUXINSTALL_HELPER_TEST_ACTION) ||
		aux_install_host_action_dispatch(&context,
			AUXINSTALL_HELPER_TEST_ACTION) != AUX_INSTALL_HOST_OK ||
		aux_install_host_action_register(&registration) != EEXIST)
		return 1;
	kept = open("/dev/null", O_RDWR | O_CLOEXEC);
	leaked = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (kept < 0 || leaked < 0)
		return 2;
	fds[0] = kept;
	snprintf(kept_text, sizeof(kept_text), "%d", kept);
	snprintf(leaked_text, sizeof(leaked_text), "%d", leaked);
	snprintf(uid_text, sizeof(uid_text), "%u", AUXINSTALL_HELPER_TEST_UID);
	snprintf(gid_text, sizeof(gid_text), "%u", AUXINSTALL_HELPER_TEST_GID);
	child_argv[0] = argv[0];
	child_argv[1] = "--probe";
	child_argv[2] = kept_text;
	child_argv[3] = leaked_text;
	child_argv[4] = uid_text;
	child_argv[5] = gid_text;
	child_argv[6] = NULL;
	spec.path = argv[0];
	spec.argv = child_argv;
	spec.envp = NULL;
	spec.uid = AUXINSTALL_HELPER_TEST_UID;
	spec.gid = AUXINSTALL_HELPER_TEST_GID;
	spec.fds = fds;
	spec.fd_count = 1;
	error = aux_install_helper_spawn(&spec, &child);
	if (error || aux_install_helper_wait(child, &status) ||
		!WIFEXITED(status) || WEXITSTATUS(status))
		return 3;
	spec.uid = 0;
	if (aux_install_helper_spawn(&spec, &child) != EINVAL)
		return 4;
	close(kept);
	close(leaked);
	return 0;
}
