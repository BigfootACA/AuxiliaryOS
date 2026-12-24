/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef APPHOST_TESTS_E2E_H
#define APPHOST_TESTS_E2E_H

/*
 * Part of the apphost of a test image alone: the end-to-end test, which is
 * root, leaves a script for a package, and it runs in the shipped application
 * after the application's own.
 */
#define APPHOST_E2E_DIRECTORY "/run/app-e2e/"

/* A key as the window gets it, by its evdev number: the view first, then the focus. */
static int apphost_test_press(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct window_event event = {
		.version = WINDOW_ABI_VERSION, .type = WINDOW_EVENT_KEYBOARD_KEY,
		.input = {.input_type = EV_KEY},
	};
	aux_lv_window *window = aux_lv_window_for_display(lv_obj_get_display(lv_screen_active()));
	int64_t code = 0;
	(void)count; (void)result;
	if (!ipcbus_value_as_int(args[0].value, &code) || code <= 0 || code > KEY_MAX || !window) {
		errno = EINVAL;
		return -1;
	}
	event.input.input_code = (uint16_t)code;
	for (event.input.input_value = 1; event.input.input_value >= 0; event.input.input_value--)
		if (apphost_event(&event, script_call_data(script)) != AUX_LV_APP_EVENT_CONSUMED)
			aux_lv_window_inject_key(window, (uint16_t)code, event.input.input_value);
	return 0;
}

/* Any method as the application's own principal; the answer is its status or a negative errno. */
static int apphost_e2e_call(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	const char *path = ipcbus_value_as_string(args[0].value, NULL);
	const char *name = ipcbus_value_as_string(args[1].value, NULL);
	ipcbus_result reply = {0};
	int bus, status;
	(void)script; (void)count;
	if (!path || !name || (bus = ipcbus_create()) < 0)
		return -1;
	status = ipcbus_call_method(bus, path, name, args[2].value, &reply) < 0 ?
		-errno : reply.status;
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	result->value = ipcbus_value_int(status);
	return result->value ? 0 : -1;
}

static int apphost_e2e_env(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	const char *name = ipcbus_value_as_string(args[0].value, NULL);
	const char *value = ipcbus_value_as_string(args[1].value, NULL);
	(void)script; (void)count; (void)result;
	return name && value ? setenv(name, value, 1) : (errno = EINVAL, -1);
}

static __attribute__((unused)) int apphost_e2e_run(apphost_runtime *runtime)
{
	static const script_api apis[] = {
		{"e2e.call", "ssv", 'v', apphost_e2e_call},
		{"e2e.env", "ss", '-', apphost_e2e_env},
		{"e2e.press", "i", '-', apphost_test_press},
	};
	char path[PKGD_PATH_MAX], *source;
	struct stat st;
	size_t length = 0;
	ssize_t count = -1;
	int fd, result = -1;

	if (snprintf(path, sizeof(path), APPHOST_E2E_DIRECTORY "%s.js",
		     runtime->manifest.id) >= (int)sizeof(path) ||
	    (fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)) < 0)
		return 0;
	source = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && !st.st_uid &&
		!(st.st_mode & 022) && st.st_size > 0 && st.st_size <= (off_t)APPHOST_SCRIPT_MAX ?
		malloc((size_t)st.st_size + 1U) : NULL;
	while (source && length < (size_t)st.st_size &&
	       (count = read(fd, source + length, (size_t)st.st_size - length)) > 0)
		length += (size_t)count;
	close(fd);
	if (source && length == (size_t)st.st_size) {
		source[length] = 0;
		if (script_add_app_apis(&runtime->engine, apis, sizeof(apis) / sizeof(*apis), runtime) == 0)
			result = runtime->script_eng->eval(&runtime->engine, source, length, path, false);
	}
	free(source);
	return result;
}

#endif
