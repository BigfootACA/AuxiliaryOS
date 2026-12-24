/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Runs /tests/selftest.js or .lua of packages packed with --tests, each in a process of
 * its own, in the engine of its started script and on a window of a fake output.
 */
#define main apphost_main
#include"../main.c"
#undef main
#include<gui/desktop-entry.h>
#include<gui/lvgl-material.h>
#include<signal.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include"../../gui/tests/window-fake.h"
#include"e2e.h"

#define TEST_PACKAGES "/usr/share/app-tests"
#define TEST_SCRIPT "/tests/selftest.js"
#define TEST_LUA "/tests/selftest.lua"
#define TEST_DONE_MS 30000
#define TEST_PROCESS_MS 60000
#define TEST_BOOTMGRD "/kifs/bin/bootd"
#define TEST_ANDROID_DATA "/system/storage/AndroidData"

/*
 * On the first line, so the lines of an error are those of the file. The timer after the
 * first is of another frame, so what was queued before a turn is done however slow it is.
 */
static const char test_head[] = "(async function(check,click,turn,pressKey,hasFocus){";
static const char test_foot[] =
	"\n})((ok,text)=>sys.call('test.check',!!ok,String(text)),name=>sys.call('test.click',name),"
	"ms=>new Promise(next=>sys.call('timer.after',ms||20,()=>sys.call('timer.after',1,()=>next()))),"
	"code=>sys.call('test.press',code),name=>sys.call('test.focused',name))"
	".then(()=>sys.call('test.done',''),error=>sys.call('test.done',String(error&&error.stack||error)||'failed'));\n";

static const char lua_head[] =
	"local function check(ok,text)sys.call('test.check',not not ok,tostring(text)) end "
	"local function click(name)sys.call('test.click',name) end "
	"local function turn(ms)coroutine.yield(ms or 20) end "
	"local test=coroutine.create(function() ";
static const char lua_foot[] =
	"\nend)\nlocal function step()\n"
	"local ok,ms=coroutine.resume(test)\n"
	"if not ok then sys.call('test.done',tostring(ms))\n"
	"elseif coroutine.status(test)=='dead' then sys.call('test.done','')\n"
	"else sys.call('timer.after',ms,step) end\n"
	"end\nstep()\n";

/* What getdents64() fills in. */
struct package_entry {
	uint64_t inode;
	int64_t offset;
	uint16_t length;
	uint8_t type;
	char name[];
};

static window_fake fake;
static apphost_runtime runtime = {.engine = {.bus = -1}, .args_fd = -1};
static aux_lv_window *window;
static const char *package;
static unsigned checks, failures;
static bool done;
static pid_t service = -1;

static void check(bool condition, const char *message)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s: %s\n", package, message);
}

static int test_check(struct script *script, script_value *args, size_t count, script_value *result)
{
	bool ok = false;
	(void)script; (void)count; (void)result;
	(void)ipcbus_value_as_bool(args[0].value, &ok);
	check(ok, ipcbus_value_as_string(args[1].value, NULL));
	return 0;
}

static int test_click(struct script *script, script_value *args, size_t count, script_value *result)
{
	const char *name = ipcbus_value_as_string(args[0].value, NULL);
	lv_obj_t *widget = native_host_find_widget(&runtime, name);
	(void)script; (void)count; (void)result;
	if (!widget) {
		errno = ENOENT;
		return -1;
	}
	return lv_obj_send_event(widget, LV_EVENT_CLICKED, NULL) == LV_RESULT_OK ? 0 : -1;
}

static int test_focused(struct script *script, script_value *args, size_t count, script_value *result)
{
	lv_obj_t *widget = native_host_find_widget(&runtime, ipcbus_value_as_string(args[0].value, NULL));
	lv_group_t *group = widget ? lv_obj_get_group(widget) : NULL;
	(void)script; (void)count;
	result->value = ipcbus_value_bool(group && lv_group_get_focused(group) == widget);
	return result->value ? 0 : -1;
}

/* Locks the stand-in for the Android data again, with another PIN. */
static int test_lock(struct script *script, script_value *args, size_t count, script_value *result)
{
	ipcbus_result answer = {0};
	int bus = ipcbus_create(), ret = -1;
	(void)script; (void)count; (void)result;
	if (bus < 0)
		return -1;
	if (!ipcbus_call_method(bus, TEST_ANDROID_DATA, "TestLock", args[0].value, &answer)) {
		ret = answer.status < 0 ? (errno = -answer.status, -1) : 0;
		ipcbus_result_release(bus, &answer);
	}
	ipcbus_destroy(bus);
	return ret;
}

static int test_done(struct script *script, script_value *args, size_t count, script_value *result)
{
	const char *error = ipcbus_value_as_string(args[0].value, NULL);
	(void)script; (void)count; (void)result;
	if (error[0])
		check(false, error);
	done = true;
	return 0;
}

static const script_api test_apis[] = {
	{"test.check", "bs", '-', test_check}, {"test.click", "s", '-', test_click},
	{"test.press", "i", '-', apphost_test_press}, {"test.focused", "s", 'b', test_focused},
	{"test.lock", "s", '-', test_lock}, {"test.done", "s", '-', test_done},
};

/* Turns the window until the test ended, or once without one. */
static bool turned(bool wait)
{
	struct pollfd loop = {.fd = runtime.loop_fd, .events = POLLIN};
	struct timespec start;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	do {
		int left = apphost_time_left(&start, TEST_DONE_MS);
		if (!left || aux_lv_window_poll(window, 0) < 0 || apphost_tick(&runtime) < 0)
			return false;
		if (wait && !done)
			(void)poll(&loop, 1, left < 20 ? left : 20);
	} while (wait && !done);
	return true;
}

static int write_file(int root, const char *path, const void *data, size_t length)
{
	int fd = openat(root, path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0500);
	bool written = fd >= 0 && write(fd, data, length) == (ssize_t)length;
	if (fd >= 0)
		close(fd);
	return written ? 0 : -1;
}

/* What pkgd lays out for the host: the archive and its libraries. */
static int install(const char *path, int root)
{
	static char data[65536];
	int from = open(path, O_RDONLY | O_CLOEXEC);
	int to = openat(root, "archive.zip", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	ssize_t length = -1;
	while (from >= 0 && to >= 0 && (length = read(from, data, sizeof(data))) > 0)
		if (write(to, data, (size_t)length) != length) {
			length = -1;
			break;
		}
	if (from >= 0)
		close(from);
	if (to >= 0)
		close(to);
	return length ? -1 : 0;
}

static int install_libraries(int root, zip_t *archive, const pkgd_manifest *manifest)
{
	if (manifest->native_lib_count && mkdirat(root, "libs", 0700) < 0)
		return -1;
	for (size_t i = 0; i < manifest->native_lib_count; i++) {
		const char *base = strrchr(manifest->native_libs[i], '/');
		char name[PKGD_PATH_MAX], *data;
		size_t length;
		int result;
		if (!base || snprintf(name, sizeof(name), "libs%s", base) >= (int)sizeof(name) ||
		    read_bundle_data(archive, manifest->native_libs[i], APPHOST_IMAGE_MAX, &data, &length) < 0)
			return -1;
		result = write_file(root, name, data, length);
		free(data);
		if (result < 0)
			return -1;
	}
	return 0;
}

static char *load_test(size_t *length)
{
	const bool lua = runtime.script_eng == &script_lua;
	const char *head = lua ? lua_head : test_head, *foot = lua ? lua_foot : test_foot;
	char *source, *text = NULL;
	if (read_bundle(runtime.archive, lua ? TEST_LUA : TEST_SCRIPT, APPHOST_SCRIPT_MAX, &source, length) < 0)
		return NULL;
	*length += strlen(head) + strlen(foot);
	if ((text = malloc(*length + 1U)))
		(void)snprintf(text, *length + 1U, "%s%s%s", head, source, foot);
	free(source);
	return text;
}

/* Stands in for the Android data the kernel unlocks: locked with a PIN, empty for no screen lock. */
struct android_data {
	int state;
	char pin[32];
};

static int android_state(const struct android_data *data, const char *state)
{
	ipcbus_value *value = ipcbus_value_string(state);
	int ret = value ? ipcbus_property_set(data->state, value) : -1;

	ipcbus_value_free(value);
	return ret;
}

static int32_t android_unlock(int bus, ipcbus_call *call, const ipcbus_message *message, void *opaque)
{
	const struct android_data *data = opaque;
	const char *pin = ipcbus_view_string(ipcbus_view_get(message->value, "pin"), NULL);
	(void)bus; (void)call;
	if (!pin || strcmp(pin, data->pin))
		return -EACCES;
	return android_state(data, "unlocked") < 0 ? -errno : 0;
}

static int32_t android_lock(int bus, ipcbus_call *call, const ipcbus_message *message, void *opaque)
{
	struct android_data *data = opaque;
	const char *pin = ipcbus_view_string(message->value, NULL);
	(void)bus; (void)call;
	if (!pin || strlen(pin) >= sizeof(data->pin))
		return -EINVAL;
	(void)strlcpy(data->pin, pin, sizeof(data->pin));
	return android_state(data, "locked") < 0 ? -errno : 0;
}

static void serve_android_data(int ready)
{
	struct android_data data = {0};
	ipcbus_value *locked = ipcbus_value_string("locked");
	int bus = ipcbus_create();

	if (bus < 0 || !locked ||
	    (data.state = ipcbus_create_property(bus, TEST_ANDROID_DATA, "State",
		    IPCBUS_PROP_READONLY, locked, NULL, NULL)) < 0 ||
	    ipcbus_create_method(bus, TEST_ANDROID_DATA, "Unlock", android_unlock, &data) < 0 ||
	    ipcbus_create_method(bus, TEST_ANDROID_DATA, "TestLock", android_lock, &data) < 0 ||
	    write(ready, "OK\n", 3) != 3)
		return;
	while (ipcbus_poll(bus, -1) >= 0);
}

/*
 * A test of what a service answers asks for the real one, before the app starts,
 * or for the stand-in of one that needs the storage of a device.
 */
static bool start_service(zip_t *archive)
{
	char name[] = "bootd", *argv[] = {name, NULL}, value[16], said[3], *source = NULL;
	struct pollfd up = {.events = POLLIN};
	size_t length = 0;
	bool asked, android, serving;
	int pair[2];

	if (read_bundle(archive, TEST_SCRIPT, APPHOST_SCRIPT_MAX, &source, &length) < 0)
		return true;
	asked = strstr(source, "\n// service: bootmgrd\n") != NULL;
	android = strstr(source, "\n// service: android-data\n") != NULL;
	free(source);
	if (!asked && !android)
		return true;
	if (pipe2(pair, 0) < 0 || (service = fork()) < 0)
		return false;
	if (!service) {
		(void)prctl(PR_SET_PDEATHSIG, SIGKILL);
		(void)close(pair[0]);
		if (android) {
			serve_android_data(pair[1]);
			_exit(1);
		}
		(void)snprintf(value, sizeof(value), "%d", pair[1]);
		(void)setenv("ESYSMGR_STARTUP_FD", value, 1);
		(void)execv(TEST_BOOTMGRD, argv);
		_exit(127);
	}
	(void)close(pair[1]);
	up.fd = pair[0];
	/* It writes once it serves; one that ends instead closes the pipe. */
	serving = poll(&up, 1, TEST_DONE_MS) == 1 && read(pair[0], said, sizeof(said)) == sizeof(said) &&
		!memcmp(said, "OK\n", sizeof(said));
	(void)close(pair[0]);
	return serving;
}

static void stop_service(void)
{
	if (service <= 0)
		return;
	(void)kill(service, SIGKILL);
	while (waitpid(service, NULL, 0) < 0 && errno == EINTR);
}

/* A launch leaves the capabilities of the entry inheritable; a child may be given them. */
static bool inherit_capabilities(zip_t *archive, const char *path)
{
	static gui_desktop_entry entry;
	struct __user_cap_header_struct header = {.version = _LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct caps[2];
	char id[GUI_DESKTOP_ENTRY_ID_MAX], *text;
	size_t length;
	bool parsed;

	if (!path[0])
		return true;
	if (gui_desktop_entry_id_from_path(id, sizeof(id), path) < 0 ||
	    read_bundle(archive, path, GUI_DESKTOP_ENTRY_FILE_MAX, &text, &length) < 0)
		return false;
	parsed = gui_desktop_entry_parse(&entry, text, length, id) == 0;
	free(text);
	if (!parsed || capget(&header, caps) < 0)
		return false;
	caps[0].inheritable |= (uint32_t)entry.capabilities;
	caps[1].inheritable |= (uint32_t)(entry.capabilities >> 32);
	return capset(&header, caps) == 0;
}

static bool start(int root)
{
	static pkgd_manifest manifest;
	const char *activity = NULL;
	char *text = NULL;
	size_t length = 0;
	zip_t *archive = open_bundle(root);
	bool ready = archive && !read_bundle(archive, "/manifest.json", APPHOST_MANIFEST_MAX, &text, &length) &&
		!pkgd_manifest_parse_stored(&manifest, text, length) &&
		!install_libraries(root, archive, &manifest) &&
		inherit_capabilities(archive, manifest.desktop_entry) && start_service(archive);
	for (size_t i = manifest.activity_count; ready && i > 0; i--)
		if (manifest.activities[i - 1U].launcher || !activity)
			activity = manifest.activities[i - 1U].id;
	free(text);
	if (archive)
		zip_discard(archive);
	if (!ready || !activity || load_activity(root, activity, &runtime) < 0)
		return false;
	runtime.system_mode = true;
	if (pkgd_app_open(runtime.manifest.id, false, "", &runtime.app) < 0)
		return false;
	pkgd_app_set_activity(runtime.app, runtime.activity.id, true, runtime.activity.state_schema);
	pkgd_app_set_permissions(runtime.app, true, true);
	return native_host_register_apis(&runtime, test_apis, sizeof(test_apis) / sizeof(*test_apis), &runtime) == 0 &&
		apphost_load_native_libs(root, &runtime) == 0;
}

static void run_package(const char *path)
{
	struct aux_lv_window_create create = {
		.width = 1280, .height = 800, .dpi = 160, .title = "app-selftest",
		.ops = &window_fake_ops, .ops_opaque = &fake, .disable_cursor = true,
	};
	char directory[] = "/tmp/app-selftest-XXXXXX";
	char *text = NULL;
	size_t length = 0;
	int root = mkdtemp(directory) ? open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;

	window_fake_init(&fake, 1280, 800);
	if (root < 0 || install(path, root) < 0 || !start(root)) {
		check(false, strerror(errno));
		return;
	}
	if ((runtime.script_eng != &script_js && runtime.script_eng != &script_lua) ||
	    !(text = load_test(&length))) {
		check(false, "the package has no " TEST_SCRIPT " or " TEST_LUA " for its engine");
		return;
	}
	/* A test of what a phone-sized output folds away asks for one. */
	if (strstr(text, "\n// output: narrow\n")) {
		window_fake_init(&fake, 360, 720);
		create.width = 360;
		create.height = 720;
	}
	window = aux_lv_window_create(&create);
	if (!window) {
		check(false, "the test window is made");
		return;
	}
	(void)aux_m3_theme_init(aux_lv_window_display(window), SHELL_PREFS_THEME_DARK);
	apphost_build((lv_obj_t *)aux_lv_window_screen(window), &runtime);
	if (runtime.failed || !runtime.ui || !turned(false))
		check(false, "the application does not start");
	else if (runtime.script_eng->eval(&runtime.engine, text, length, TEST_SCRIPT, false) < 0)
		check(false, "the test script cannot be run");
	else if (!turned(true))
		check(false, runtime.ui && aux_lv_script_ui_closed(runtime.ui) ?
			"the application closed before the test ended" : "the test does not end");
	else
		check(checks > 0, "the test checked nothing");
	free(text);
	apphost_cleanup(&runtime);
	check(!runtime.abandoned, "closing stops the work of the library");
	aux_lv_window_destroy(window);
	window_fake_fini(&fake);
	stop_service();
}

/* True when a process of its own ran the package without a failure. */
static bool passed(const char *path)
{
	struct pollfd ended = {.events = POLLIN};
	int pair[2], status = 0;
	pid_t child;

	package = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	(void)fflush(stdout);
	if (pipe2(pair, O_CLOEXEC) < 0 || (child = fork()) < 0) {
		check(false, strerror(errno));
		return false;
	}
	if (!child) {
		close(pair[0]);
		run_package(path);
		printf("app-selftest: %s: %u passed, %u failed\n", package, checks - failures, failures);
		(void)fflush(stdout);
		_exit(failures ? 1 : 0);
	}
	close(pair[1]);
	ended.fd = pair[0];
	if (poll(&ended, 1, TEST_PROCESS_MS) == 0) {
		printf("FAIL: %s: the package is still running\n", package);
		(void)kill(child, SIGKILL);
	}
	close(pair[0]);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR);
	if (WIFSIGNALED(status))
		printf("FAIL: %s: ended by signal %d\n", package, WTERMSIG(status));
	return WIFEXITED(status) && !WEXITSTATUS(status);
}

int main(int argc, char **argv)
{
	static _Alignas(uint64_t) char entries[8192];
	static char path[PATH_MAX];
	unsigned packages = 0, failed = 0;
	int directory = -1;
	ssize_t length;

	(void)mkdir("/tmp", 0777);
	/* What the kernel gives a test it starts as init. */
	if (argc == 2 && !strcmp(argv[1], "--test"))
		argc = 1;
	for (int i = 1; i < argc; i++, packages++)
		failed += !passed(argv[i]);
	if (argc < 2)
		directory = open(TEST_PACKAGES, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	while (directory >= 0 && (length = getdents64(directory, entries, sizeof(entries))) > 0)
		for (ssize_t at = 0; at < length;) {
			const struct package_entry *entry = (const void *)(entries + at);
			const char *suffix = strrchr(entry->name, '.');
			at += entry->length;
			if (!suffix || strcmp(suffix, ".zip"))
				continue;
			(void)snprintf(path, sizeof(path), TEST_PACKAGES "/%s", entry->name);
			packages++;
			failed += !passed(path);
		}
	if (directory >= 0)
		close(directory);
	printf("app-selftest: %u packages passed, %u failed\n", packages - failed, failed);
	return failed || !packages ? 1 : 0;
}
