/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "service.h"
#include "runtime.h"
#include "wasm.h"

#include <auxinstall/host-api.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "wasm_export.h"

#define AUXINSTALL_WASM_STACK (16U * 1024U)
#define AUXINSTALL_WASM_HEAP (16U * 1024U)
#define AUXINSTALL_WASM_MEMORY (16U * 1024U * 1024U)
#define AUXINSTALL_WASM_FUEL 50000000U
#define AUXINSTALL_WASM_ERROR 256U

static struct auxinstall_service *active_service;
static char raw_event_copied[AUX_INSTALL_HOST_MAX_TEXT + 1];

static bool wasm_error_mentions_memory(const char *text)
{
	return text && (strstr(text, "memory") || strstr(text, "Memory") ||
		strstr(text, "alloc") || strstr(text, "heap"));
}

static int32_t app_range(wasm_module_inst_t instance, uint32_t offset,
	uint32_t size, void **native)
{
	uint64_t end = (uint64_t)offset + size;

	if (end > UINT32_MAX || !wasm_runtime_validate_app_addr(instance, offset, size))
		return AUX_INSTALL_HOST_E_ARGUMENT;
	*native = wasm_runtime_addr_app_to_native(instance, offset);
	return *native ? AUX_INSTALL_HOST_OK : AUX_INSTALL_HOST_E_ARGUMENT;
}

static void raw_version(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_return_type(int32_t, args);
	(void)env;
	native_raw_set_return(AUX_INSTALL_HOST_ABI_VERSION);
}

static void raw_command(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_return_type(int32_t, args);
	(void)env;
	native_raw_set_return(active_service ? active_service->command :
		AUX_INSTALL_HOST_E_STATE);
}

static void raw_file_open(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_get_arg(uint32_t, name, args);
	native_raw_get_arg(uint32_t, name_len, args);
	native_raw_get_arg(uint32_t, handle_out, args);
	native_raw_get_arg(uint32_t, size_out, args);
	native_raw_return_type(int32_t, args);
	wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
	char copied[AUX_INSTALL_NAME_MAX + 1];
	void *native;
	int fd = -1;
	struct stat info;

	if (!active_service || name_len == 0 || name_len > AUX_INSTALL_NAME_MAX ||
		app_range(instance, name, name_len, &native) ||
		app_range(instance, handle_out, sizeof(uint32_t), &native) ||
		app_range(instance, size_out, sizeof(uint64_t), &native))
		goto argument;
	if (app_range(instance, name, name_len, &native))
		goto argument;
	memcpy(copied, native, name_len);
	copied[name_len] = 0;
	if (strchr(copied, '/') || !strcmp(copied, ".") || !strcmp(copied, ".."))
		goto policy;
	{
		char path[sizeof(AUXINSTALL_SOURCE_ROOT) + AUX_INSTALL_NAME_MAX + 2];
		if (snprintf(path, sizeof(path), "%s/%s", AUXINSTALL_SOURCE_ROOT,
			copied) < 0)
			goto argument;
		fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	}
	if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode))
		goto io;
	for (unsigned index = 0; index < AUXINSTALL_MAX_HANDLES; index++) {
		if (active_service->handles[index] >= 0)
			continue;
		active_service->handles[index] = fd;
		active_service->handle_sizes[index] = (uint64_t)info.st_size;
		*(uint32_t *)wasm_runtime_addr_app_to_native(instance, handle_out) = index + 1;
		*(uint64_t *)wasm_runtime_addr_app_to_native(instance, size_out) =
			(uint64_t)info.st_size;
		native_raw_set_return(AUX_INSTALL_HOST_OK);
		return;
	}
io:
	if (fd >= 0)
		close(fd);
	native_raw_set_return(AUX_INSTALL_HOST_E_IO);
	return;
policy:
	native_raw_set_return(AUX_INSTALL_HOST_E_POLICY);
	return;
argument:
	native_raw_set_return(AUX_INSTALL_HOST_E_ARGUMENT);
}

static void raw_file_read(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_get_arg(uint32_t, handle, args);
	native_raw_get_arg(uint64_t, offset, args);
	native_raw_get_arg(uint32_t, buffer, args);
	native_raw_get_arg(uint32_t, capacity, args);
	native_raw_get_arg(uint32_t, length_out, args);
	native_raw_return_type(int32_t, args);
	wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
	uint8_t *native;
	uint32_t *output;
	uint32_t index;
	ssize_t count;

	if (!active_service || !handle || handle > AUXINSTALL_MAX_HANDLES ||
		!capacity || capacity > AUX_INSTALL_HOST_MAX_IO ||
		active_service->handles[handle - 1] < 0 ||
		app_range(instance, buffer, capacity, (void **)&native) ||
		app_range(instance, length_out, sizeof(*output), (void **)&output))
		goto argument;
	index = handle - 1;
	if (offset > active_service->handle_sizes[index])
		goto argument;
	if (capacity > active_service->handle_sizes[index] - offset)
		capacity = (uint32_t)(active_service->handle_sizes[index] - offset);
	count = pread(active_service->handles[index], native, capacity, (off_t)offset);
	if (count < 0)
		goto io;
	*output = (uint32_t)count;
	native_raw_set_return(AUX_INSTALL_HOST_OK);
	return;
io:
	native_raw_set_return(AUX_INSTALL_HOST_E_IO);
	return;
argument:
	native_raw_set_return(AUX_INSTALL_HOST_E_ARGUMENT);
}

static void raw_file_close(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_get_arg(uint32_t, handle, args);
	native_raw_return_type(int32_t, args);
	(void)env;
	if (!active_service || !handle || handle > AUXINSTALL_MAX_HANDLES ||
		active_service->handles[handle - 1] < 0) {
		native_raw_set_return(AUX_INSTALL_HOST_E_ARGUMENT);
		return;
	}
	close(active_service->handles[handle - 1]);
	active_service->handles[handle - 1] = -1;
	active_service->handle_sizes[handle - 1] = 0;
	native_raw_set_return(AUX_INSTALL_HOST_OK);
}

static void raw_action(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_get_arg(uint32_t, action, args);
	native_raw_get_arg(uint32_t, item, args);
	native_raw_return_type(int32_t, args);
	(void)env;
	native_raw_set_return(active_service ? auxinstall_host_action(active_service,
		action, item) : AUX_INSTALL_HOST_E_STATE);
}

static void raw_action_state(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_get_arg(uint32_t, item, args);
	native_raw_get_arg(uint32_t, state_out, args);
	native_raw_return_type(int32_t, args);
	wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
	uint32_t *state;

	if (!active_service || item >= 128 ||
		app_range(instance, state_out, sizeof(*state), (void **)&state)) {
		native_raw_set_return(AUX_INSTALL_HOST_E_ARGUMENT);
		return;
	}
	*state = active_service->journal.item_state[item];
	native_raw_set_return(AUX_INSTALL_HOST_OK);
}

static void raw_set_active(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_return_type(int32_t, args);
	(void)env;
	(void)active_service;
	native_raw_set_return(AUX_INSTALL_HOST_E_UNSUPPORTED);
}

static void raw_event(wasm_exec_env_t env, uint64_t *args)
{
	native_raw_get_arg(uint32_t, kind, args);
	native_raw_get_arg(uint32_t, subtype, args);
	native_raw_get_arg(uint32_t, text, args);
	native_raw_get_arg(uint32_t, text_len, args);
	native_raw_get_arg(uint64_t, done, args);
	native_raw_get_arg(uint64_t, total, args);
	native_raw_return_type(int32_t, args);
	wasm_module_inst_t instance = wasm_runtime_get_module_inst(env);
	void *native;

	if (!active_service || text_len > AUX_INSTALL_HOST_MAX_TEXT ||
		(text_len && app_range(instance, text, text_len, &native))) {
		native_raw_set_return(AUX_INSTALL_HOST_E_ARGUMENT);
		return;
	}
	if (text_len) {
		memcpy(raw_event_copied, native, text_len);
		raw_event_copied[text_len] = 0;
	}
	if (kind == AUX_INSTALL_HOST_EVENT_PROGRESS && !text_len && !subtype) {
		auxinstall_emit_progress(active_service, done, total,
			active_service->current_item, true);
		native_raw_set_return(AUX_INSTALL_HOST_OK);
		return;
	}
	if (kind == AUX_INSTALL_HOST_EVENT_STEP && text_len && subtype >= 1 && subtype <= 4) {
		auxinstall_emit_step(active_service, raw_event_copied,
			subtype == 1 ? AUX_INSTALL_STEP_PENDING :
			subtype == 2 ? AUX_INSTALL_STEP_RUNNING :
			subtype == 3 ? AUX_INSTALL_STEP_DONE : AUX_INSTALL_STEP_FAILED,
			active_service->current_item, true);
		native_raw_set_return(AUX_INSTALL_HOST_OK);
		return;
	}
	if (kind == AUX_INSTALL_HOST_EVENT_LOG && text_len && subtype >= 1 && subtype <= 4) {
		auxinstall_emit_log(active_service,
			subtype == 1 ? AUX_INSTALL_LOG_DEBUG : subtype == 2 ? AUX_INSTALL_LOG_INFO :
				subtype == 3 ? AUX_INSTALL_LOG_WARN : AUX_INSTALL_LOG_ERROR,
			raw_event_copied);
		native_raw_set_return(AUX_INSTALL_HOST_OK);
		return;
	}
	native_raw_set_return(AUX_INSTALL_HOST_E_ARGUMENT);
}

static NativeSymbol host_symbols[] = {
	{"version", raw_version, NULL, NULL},
	{"command", raw_command, NULL, NULL},
	{"file_open", raw_file_open, NULL, NULL},
	{"file_read", raw_file_read, NULL, NULL},
	{"file_close", raw_file_close, NULL, NULL},
	{"action", raw_action, NULL, NULL},
	{"action_state", raw_action_state, NULL, NULL},
	{"request_set_active", raw_set_active, NULL, NULL},
	{"event", raw_event, NULL, NULL},
};

int auxinstall_run_wasm(struct auxinstall_service *service, const void *data,
	size_t size, char *error, size_t error_size)
{
	InstantiationArgs args = {
		.default_stack_size = AUXINSTALL_WASM_STACK,
		.host_managed_heap_size = AUXINSTALL_WASM_HEAP,
		.max_memory_pages = AUXINSTALL_WASM_MEMORY / 65536,
	};
	wasm_module_t module = NULL;
	wasm_module_inst_t instance = NULL;
	wasm_exec_env_t env = NULL;
	wasm_function_inst_t entry;
	uint32_t result;
	bool registered = false;
	int error_code = AUX_INSTALL_EXIT_MODULE;

	if (!service || !data || !size || size > AUXINSTALL_MAX_MODULE || !error ||
		!error_size)
		return AUX_INSTALL_HOST_E_ARGUMENT;
	error[0] = 0;
	if (auxinstall_wasm_runtime_init()) {
		snprintf(error, error_size, "runtime: initialization failed");
		error_code = AUXINSTALL_WASM_ERROR_RUNTIME;
		goto fail;
	}
	if (!wasm_runtime_register_natives_raw(AUX_INSTALL_HOST_MODULE, host_symbols,
		sizeof(host_symbols) / sizeof(host_symbols[0]))) {
		snprintf(error, error_size, "load: native registration failed");
		error_code = AUXINSTALL_WASM_ERROR_LOAD;
		goto fail;
	}
	registered = true;
	module = wasm_runtime_load((uint8_t *)data, (uint32_t)size, error,
		(uint32_t)error_size);
	if (!module) {
		char detail[256];

		snprintf(detail, sizeof(detail), "%s", error[0] ? error : "invalid module");
		snprintf(error, error_size, "load: %s", detail);
		error_code = AUXINSTALL_WASM_ERROR_LOAD;
		goto unregister;
	}
	if (wasm_runtime_get_import_count(module) == 0) {
		snprintf(error, error_size, "load: module has no host imports");
		error_code = AUXINSTALL_WASM_ERROR_LOAD;
		goto destroy;
	}
	instance = wasm_runtime_instantiate_ex(module, &args, error,
		(uint32_t)error_size);
	if (!instance) {
		char detail[256];

		snprintf(detail, sizeof(detail), "%s", error[0] ? error : "instantiate failed");
		snprintf(error, error_size, "%s: %s",
			wasm_error_mentions_memory(detail) ? "memory" : "instantiate", detail);
		error_code = wasm_error_mentions_memory(detail) ?
			AUXINSTALL_WASM_ERROR_MEMORY : AUXINSTALL_WASM_ERROR_INSTANTIATE;
		goto destroy;
	}
	entry = wasm_runtime_lookup_function(instance, "aux_install_main");
	if (!entry || wasm_func_get_param_count(entry, instance) != 1 ||
		wasm_func_get_result_count(entry, instance) != 1) {
		snprintf(error, error_size, "entry: aux_install_main signature rejected");
		error_code = AUXINSTALL_WASM_ERROR_ENTRY;
		goto destroy;
	}
	env = wasm_runtime_create_exec_env(instance, AUXINSTALL_WASM_STACK);
	if (!env) {
		snprintf(error, error_size, "instantiate: execution environment allocation failed");
		error_code = AUXINSTALL_WASM_ERROR_MEMORY;
		goto destroy;
	}
	active_service = service;
	wasm_runtime_set_instruction_count_limit(env, AUXINSTALL_WASM_FUEL);
	result = AUX_INSTALL_HOST_ABI_VERSION;
	if (!wasm_runtime_call_wasm(env, entry, 1, &result)) {
		const char *exception = wasm_runtime_get_exception(instance);
		snprintf(error, error_size, "%s: %s",
			wasm_error_mentions_memory(exception) ? "memory" : "trap",
			exception ? exception : "WASM trap");
		error_code = wasm_error_mentions_memory(exception) ?
			AUXINSTALL_WASM_ERROR_MEMORY : AUXINSTALL_WASM_ERROR_TRAP;
		goto clear;
	}
	if ((int32_t)result) {
		snprintf(error, error_size, "action: host result %d", (int32_t)result);
		error_code = AUXINSTALL_WASM_ERROR_ACTION;
		goto clear;
	}
	error_code = 0;
clear:
	active_service = NULL;
	wasm_runtime_destroy_exec_env(env);
destroy:
	if (instance)
		wasm_runtime_deinstantiate(instance);
	if (module)
		wasm_runtime_unload(module);
unregister:
	if (registered)
		(void)wasm_runtime_unregister_natives(AUX_INSTALL_HOST_MODULE, host_symbols);
fail:
	if (error_code && !error[0])
		snprintf(error, error_size, "WASM module rejected");
	return error_code;
}
