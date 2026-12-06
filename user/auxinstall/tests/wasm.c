// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../runtime.h"
#include "../service.h"
#include "../wasm.h"

#include <auxinstall/helper.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const uint8_t module[] = {
	0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
	0x01, 0x0a, 0x02, 0x60, 0x00, 0x01, 0x7f, 0x60, 0x01,
	0x7f, 0x01, 0x7f,
	0x02, 0x16, 0x01, 0x0a, 'a', 'u', 'x', 'i', 'n', 's',
	't', 'a', 'l', 'l', 0x07, 'v', 'e', 'r', 's', 'i', 'o',
	'n', 0x00, 0x00,
	0x03, 0x02, 0x01, 0x01,
	0x07, 0x14, 0x01, 0x10, 'a', 'u', 'x', '_', 'i', 'n',
	's', 't', 'a', 'l', 'l', '_', 'm', 'a', 'i', 'n', 0x00, 0x01,
	0x0a, 0x09, 0x01, 0x07, 0x00, 0x10, 0x00, 0x1a, 0x41,
	0x00, 0x0b,
};

static const uint8_t growth_module[] = {
	0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
	0x01, 0x0a, 0x02, 0x60, 0x00, 0x01, 0x7f, 0x60,
	0x01, 0x7f, 0x01, 0x7f,
	0x02, 0x16, 0x01, 0x0a, 'a', 'u', 'x', 'i', 'n', 's',
	't', 'a', 'l', 'l', 0x07, 'v', 'e', 'r', 's', 'i', 'o',
	'n', 0x00, 0x00,
	0x03, 0x02, 0x01, 0x01,
	0x05, 0x04, 0x01, 0x01, 0x01, 0x02,
	0x07, 0x14, 0x01, 0x10, 'a', 'u', 'x', '_', 'i', 'n',
	's', 't', 'a', 'l', 'l', '_', 'm', 'a', 'i', 'n', 0x00, 0x01,
	0x0a, 0x0b, 0x01, 0x09, 0x00, 0x41, 0x01, 0x40, 0x00,
	0x1a, 0x41, 0x00, 0x0b,
};

/* Declares a 4 GiB maximum and succeeds only when growing to 301 pages fails. */
static const uint8_t limit_module[] = {
	0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
	0x01, 0x0a, 0x02, 0x60, 0x00, 0x01, 0x7f, 0x60,
	0x01, 0x7f, 0x01, 0x7f,
	0x02, 0x16, 0x01, 0x0a, 'a', 'u', 'x', 'i', 'n', 's',
	't', 'a', 'l', 'l', 0x07, 'v', 'e', 'r', 's', 'i', 'o',
	'n', 0x00, 0x00,
	0x03, 0x02, 0x01, 0x01,
	0x05, 0x06, 0x01, 0x01, 0x01, 0x80, 0x80, 0x04,
	0x07, 0x14, 0x01, 0x10, 'a', 'u', 'x', '_', 'i', 'n',
	's', 't', 'a', 'l', 'l', '_', 'm', 'a', 'i', 'n', 0x00, 0x01,
	0x0a, 0x0c, 0x01, 0x0a, 0x00, 0x41, 0xac, 0x02, 0x40, 0x00,
	0x41, 0x7f, 0x47, 0x0b,
};

static const uint8_t invalid_module[] = {0x00, 0x61, 0x73, 0x6d};

static const uint8_t action_module[] = {
	0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
	0x01, 0x10, 0x03, 0x60, 0x00, 0x01, 0x7f, 0x60,
	0x01, 0x7f, 0x01, 0x7f, 0x60, 0x02, 0x7f, 0x7f,
	0x01, 0x7f,
	0x02, 0x15, 0x01, 0x0a, 'a', 'u', 'x', 'i', 'n', 's',
	't', 'a', 'l', 'l', 0x06, 'a', 'c', 't', 'i', 'o', 'n',
	0x00, 0x02,
	0x03, 0x02, 0x01, 0x01,
	0x07, 0x14, 0x01, 0x10, 'a', 'u', 'x', '_', 'i', 'n',
	's', 't', 'a', 'l', 'l', '_', 'm', 'a', 'i', 'n', 0x00, 0x01,
	0x0a, 0x0a, 0x01, 0x08, 0x00, 0x41, 0x02, 0x41, 0x00,
	0x10, 0x00, 0x0b,
};

static unsigned int checks;
static unsigned int failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall wasm: %s\n", name);
	}
}

void auxinstall_emit_step(struct auxinstall_service *service, const char *id,
	const char *state, unsigned int item, bool has_item)
{
	(void)service;
	(void)id;
	(void)state;
	(void)item;
	(void)has_item;
}

void auxinstall_service_init(struct auxinstall_service *service, int output_fd)
{
	memset(service, 0, sizeof(*service));
	service->device_fd = -1;
	service->esp_dir_fd = -1;
	service->source_artifact_fd = -1;
	service->output_fd = output_fd;
	for (unsigned int index = 0; index < AUXINSTALL_MAX_HANDLES; index++)
		service->handles[index] = -1;
}

void auxinstall_emit_progress(struct auxinstall_service *service,
	uint64_t done, uint64_t total, unsigned int item, bool has_item)
{
	(void)service;
	(void)done;
	(void)total;
	(void)item;
	(void)has_item;
}

void auxinstall_emit_log(struct auxinstall_service *service, const char *level,
	const char *message)
{
	(void)service;
	(void)level;
	(void)message;
}

int auxinstall_host_action(struct auxinstall_service *service,
	unsigned int action, unsigned int item)
{
	(void)service;
	(void)action;
	(void)item;
	return AUX_INSTALL_HOST_E_UNSUPPORTED;
}

static int run_module_data(const uint8_t *data, size_t size, char *error,
	size_t error_size)
{
	struct auxinstall_service service;
	uint8_t *copy = malloc(size);
	int result;

	/* The loader rewrites the code section in place, so the module must be writable. */
	if (!copy)
		return AUX_INSTALL_EXIT_INTERNAL;
	memcpy(copy, data, size);
	auxinstall_service_init(&service, -1);
	service.command = AUX_INSTALL_COMMAND_INSTALL;
	result = auxinstall_run_wasm(&service, copy, size, error, error_size);
	free(copy);
	return result;
}

static int run_module(void)
{
	char error[256];
	int result = run_module_data(module, sizeof(module), error, sizeof(error));

	if (result)
		printf("FAIL auxinstall wasm: %s\n", error);
	return result;
}

static int run_growth_module(void)
{
	char error[256];
	int result = run_module_data(growth_module, sizeof(growth_module), error,
		sizeof(error));

	if (result)
		printf("FAIL auxinstall wasm growth: %s\n", error);
	return result;
}

static int run_limit_module(void)
{
	char error[256];
	int result = run_module_data(limit_module, sizeof(limit_module), error,
		sizeof(error));

	if (result)
		printf("FAIL auxinstall wasm limit: %s\n", error);
	return result;
}

static int run_action_module(char *error, size_t error_size)
{
	return run_module_data(action_module, sizeof(action_module), error,
		error_size);
}

static int child_main(void)
{
	if (run_module())
		return 1;
	auxinstall_wasm_runtime_shutdown();
	return 0;
}

int main(int argc, char **argv)
{
	struct auxinstall_service initialized;
	struct aux_install_helper_spec spec = {0};
	char *child_argv[] = {argv[0], (char *)"--child", NULL};
	pid_t child = -1;
	int status;

	if (argc == 2 && !strcmp(argv[1], "--child"))
		return child_main();
	auxinstall_service_init(&initialized, -1);
	check(initialized.output_fd == -1 && initialized.device_fd == -1 &&
		initialized.handles[0] == -1,
		"service initialization disables output and unopened descriptors");
	check(!run_module(), "minimal module initializes runtime and runs");
	check(!auxinstall_wasm_runtime_init(), "runtime initializes once");
	check(!run_module(), "second module uses existing runtime");
	check(!run_growth_module(), "linear memory grows through the host allocator");
	check(!run_limit_module(), "a module cannot grow past the 16 MiB limit");
	{
		char error[256];
		int result = run_module_data(invalid_module, sizeof(invalid_module), error,
			sizeof(error));

		check(result == AUXINSTALL_WASM_ERROR_LOAD,
			"module load failure has a distinct error code");
		check(strstr(error, "load") != NULL,
			"module load failure preserves detail");
		memset(error, 0, sizeof(error));
		result = run_action_module(error, sizeof(error));
		check(result == AUXINSTALL_WASM_ERROR_ACTION,
			"host action failure has a distinct error code");
		check(strstr(error, "action") != NULL,
			"host action failure preserves detail");
	}
	auxinstall_wasm_runtime_shutdown();
	if (getuid() == 0) {
		spec.path = argv[0];
		spec.argv = child_argv;
		spec.uid = 1000;
		spec.gid = 1000;
		check(!aux_install_helper_spawn(&spec, &child),
			"spawn restricted WAMR child");
		if (child > 0)
			check(!aux_install_helper_wait(child, &status) && WIFEXITED(status) &&
				!WEXITSTATUS(status), "restricted WAMR child runs module");
	}
	printf("auxinstall wasm: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
