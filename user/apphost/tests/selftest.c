/* SPDX-License-Identifier: LGPL-3.0-or-later */

/* Runs the host's own code on a window of a fake output. */
#define main apphost_main
#include"../main.c"
#undef main
#include<gui/lvgl-material.h>
#include"../../gui/tests/window-fake.h"

#define TEST_WAIT_MS 3000

static window_fake fake;
static apphost_runtime runtime = {.engine = {.bus = -1}, .args_fd = -1};
static aux_lv_window *window;
static char seen[4096];
static unsigned checks, failures;

static const char view[] =
	"<component><view extends=\"lv_obj\" name=\"root\" width=\"100%\" height=\"100%\">"
	"<lv_obj name=\"page\" width=\"100%\" height=\"100%\" hidden=\"true\"/>"
	"</view></component>";

static const char source[] =
	"var say = text => sys.call('test.log', text), dirty = true, overlay;\n"
	"app.on('newargs', args => say('newargs ' + args[0]));\n"
	"app.on('hidden', () => Promise.resolve().then(() => say('hidden')));\n"
	"app.on('close', () => { say('close'); return !dirty; });\n"
	"ui.on('ready', event => say('ready ' + event.id));\n"
	"ui.on('done', event => say('done ' + event.error + ' ' + event.result));\n"
	"say('args ' + app.args()[0]);\n";

static void check(bool condition, const char *message)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", message);
}

static int test_log(struct script *script, script_value *args, size_t count, script_value *result)
{
	size_t used = strlen(seen);
	(void)script; (void)count; (void)result;
	snprintf(seen + used, sizeof(seen) - used, "%s\n", ipcbus_value_as_string(args[0].value, NULL));
	return 0;
}

static const script_api test_apis[] = {{"test.log", "s", '-', test_log}};

static void run(const char *text)
{
	check(runtime.script_eng->eval(&runtime.engine, text, strlen(text), "<test.js>", false) == 0, text);
}

/* Turns the window until the script said text. */
static bool said(const char *text)
{
	struct pollfd loop = {.fd = runtime.loop_fd, .events = POLLIN};
	struct timespec start;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (!strstr(seen, text)) {
		if (!apphost_time_left(&start, TEST_WAIT_MS))
			return false;
		(void)aux_lv_window_poll(window, 0);
		if (apphost_tick(&runtime) < 0)
			return false;
		(void)poll(&loop, 1, 5);
	}
	return true;
}

static lv_obj_t *find_label(lv_obj_t *object, const char *text)
{
	if (!object || lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN))
		return NULL;
	if (lv_obj_check_type(object, &lv_label_class) && !strcmp(lv_label_get_text(object), text))
		return object;
	for (uint32_t i = 0; i < lv_obj_get_child_count(object); i++) {
		lv_obj_t *found = find_label(lv_obj_get_child(object, (int32_t)i), text);
		if (found)
			return found;
	}
	return NULL;
}

static bool click(const char *text)
{
	lv_obj_t *found = NULL;
	for (lv_display_t *display = lv_display_get_next(NULL); display && !found;
	     display = lv_display_get_next(display))
		if (!(found = find_label(lv_display_get_layer_top(display), text)))
			found = find_label(lv_display_get_screen_active(display), text);
	while (found && !lv_obj_has_flag(found, LV_OBJ_FLAG_CLICKABLE))
		found = lv_obj_get_parent(found);
	if (found)
		(void)lv_obj_send_event(found, LV_EVENT_CLICKED, NULL);
	return found != NULL;
}

static void send_args(int fd, const char *path)
{
	ipcbus_writer writer;
	const void *data;
	size_t length;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_array_begin(&writer);
	ipcbus_write_string(&writer, path);
	ipcbus_write_array_end(&writer);
	check(ipcbus_writer_finish(&writer, &data, &length) == 0 &&
		send(fd, data, length, 0) == (ssize_t)length, "launch arguments are sent");
	ipcbus_writer_fini(&writer);
}

static void test_args(int peer)
{
	check(said("args /first"), "the script starts with the arguments of its launch");
	check(send(peer, "junk", 4, 0) == 4, "a broken message is sent");
	send_args(peer, "/second");
	check(said("newargs /second"), "a later launch reaches the script past a broken one");
	run("say('again ' + app.args()[0]);\n");
	check(said("again /second"), "app.args tells the last arguments");
}

static void test_close(void)
{
	check(!apphost_close_request(&runtime), "a handler that answers false keeps the window");
	run("dirty = false;\n");
	check(apphost_close_request(&runtime) && runtime.close_asked,
		"any other answer lets it go");
	run("app.on('close', () => { throw new Error('expected by the test'); });\n");
	check(apphost_close_request(&runtime), "a handler that fails lets it go");
	runtime.close_asked = false;
}

static void test_hidden(void)
{
	aux_lv_app_request_redraw();
	apphost_activity(WINDOW_ACTIVITY_PAUSED, &runtime);
	check(strstr(seen, "hidden\n") != NULL, "hidden runs before the activity call returns");
}

static void test_timer(void)
{
	struct pollfd loop = {.fd = runtime.loop_fd, .events = POLLIN};
	check(apphost_tick(&runtime) == 0, "the window has nothing left to do");
	run("var timer = sys.call('timer.after', 60, () => say('timer'));\n");
	for (unsigned int i = 0; i < 4 && apphost_tick(&runtime) == 0; i++);
	check(!strstr(seen, "timer\n") && runtime.timer_due > 0, "a timer waits for its time");
	check(poll(&loop, 1, 1000) == 1, "a due timer wakes an idle window");
	check(said("timer\n"), "the timer runs");
	(void)apphost_tick(&runtime);
	check(runtime.timer_due == -1, "no timer is left to wake for");
}

static void test_watch(void)
{
	uint64_t id = 0;
	int ends[2];
	char byte = 'x';
	if (pipe2(ends, O_CLOEXEC) < 0) {
		check(false, "a pipe is made");
		return;
	}
	check(native_host_watch_fd(&runtime, ends[0], POLLIN, "ready", NULL, &id) == 0 && id,
		"a pipe is watched");
	check(write(ends[1], &byte, 1) == 1 && said("ready "), "the script hears of what is readable");
	check(read(ends[0], &byte, 1) == 1 && native_host_unwatch_fd(&runtime, id) == 0 &&
		native_host_unwatch_fd(&runtime, id) < 0 && errno == ENOENT, "a watch ends once");
	close(ends[0]);
	close(ends[1]);
}

static void answer(const char *text, const char *expected)
{
	(void)said(" shown");
	check(click(text), "the overlay has the button");
	check(said(expected), "the overlay answers once it is chosen");
	seen[0] = 0;
}

static bool test_window_log(const struct window_event *event, void *opaque);
static int test_window_key(uint32_t code, int32_t value);

struct test_window_log {
	struct window_event events[8];
	unsigned count;
	uint64_t unwatch;
	bool take;
};

/* A sheet takes the keyboard from the view it shares the window with, and gives it back. */
static void test_sheet_keys(void)
{
	struct test_window_log log = {0};
	uint64_t id = 0;
	lv_group_t *group = lv_group_get_default();
	lv_obj_t *field = lv_textarea_create(lv_screen_active()), *item;
	check(group && field && native_host_watch_window(&runtime, test_window_log, &log, &id) == 0,
		"a view with a text field and a library is shown");
	if (!group || !field)
		return;
	lv_group_focus_obj(field);
	seen[0] = 0;
	run("ui.menu([{id: 'off', label: 'Off', enabled: false}, {id: 'on', label: 'On'}],\n"
		"  answer => say('menu ' + answer.id));\n"
		"say('menu shown');\n");
	(void)said("menu shown");
	item = lv_group_get_focused(group);
	check(item && item != field && lv_obj_get_index(item) == 1 && !lv_obj_has_state(item, LV_STATE_DISABLED),
		"a menu focuses its first enabled item");
	(void)test_window_key(KEY_A, 1);
	(void)test_window_key(KEY_A, 0);
	check(!log.count && test_window_key(KEY_ENTER, 2) == AUX_LV_APP_EVENT_CONSUMED,
		"a library gets no key while a menu is open, and a held Enter chooses nothing");
	lv_group_focus_obj(field);
	check(test_window_key(KEY_B, 1) == AUX_LV_APP_EVENT_CONSUMED && lv_group_get_focused(group) == item,
		"a key brings the focus back into the menu");
	(void)test_window_key(KEY_B, 0);
	check(test_window_key(KEY_ESC, 1) == AUX_LV_APP_EVENT_CONSUMED && said("menu cancel") &&
		lv_group_get_focused(group) == field, "Escape closes the menu and gives the focus back");
	(void)test_window_key(KEY_ESC, 0);
	check(!log.count, "the library sees nothing of the Escape");
	(void)test_window_key(KEY_C, 1);
	(void)test_window_key(KEY_C, 0);
	check(log.count == 2, "the library gets the keys again once the menu is closed");
	(void)native_host_unwatch_touch(&runtime, id);
	lv_obj_delete(field);
	seen[0] = 0;
	run("ui.dialog({title: 'Sort', fields: [{name: 'by', type: 'select', options: ['Name', 'Size']},\n"
		"  {name: 'text'}], actions: [{id: 'cancel', label: 'Keep'}, {id: 'sort', label: 'Sort now'}]},\n"
		"  answer => say('fields ' + answer.id));\n"
		"say('fields shown');\n");
	(void)said("fields shown");
	group = lv_group_get_default();
	item = group ? lv_group_get_focused(group) : NULL;
	check(item && lv_obj_check_type(item, &lv_dropdown_class), "a dialog focuses its first field");
	answer("Keep", "fields cancel");
}

/* A key as the window gets it: the view first, then the focus. */
static void press_key(uint32_t code)
{
	if (test_window_key(code, 1) != AUX_LV_APP_EVENT_CONSUMED)
		aux_lv_window_inject_key(window, (uint16_t)code, 1);
	(void)test_window_key(code, 0);
	aux_lv_window_inject_key(window, (uint16_t)code, 0);
}

static bool inside(const lv_obj_t *object, const lv_obj_t *parent)
{
	while (object && object != parent)
		object = lv_obj_get_parent(object);
	return object != NULL;
}

/* Tab and the arrows go round in an open sheet, also over a view with too much to list. */
static void test_sheet_focus(void)
{
	static const uint32_t keys[] = {
		KEY_TAB, KEY_TAB, KEY_TAB, KEY_TAB, KEY_UP, KEY_UP, KEY_UP, KEY_UP, KEY_DOWN, KEY_DOWN,
		KEY_DOWN, KEY_DOWN, KEY_LEFT, KEY_RIGHT, BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT,
	};
	lv_group_t *group = lv_group_get_default();
	lv_obj_t *view = lv_obj_create(lv_screen_active()), *below = NULL, *top, *first;
	check(group && view, "a view is shown for a sheet");
	if (!group || !view)
		return;
	for (unsigned full = 0; full < 2; full++) {
		bool kept = true, moved = false;
		for (unsigned i = 0; full && i < 600; i++)
			lv_label_set_text(lv_label_create(view), "row");
		below = lv_button_create(view);
		lv_label_set_text(lv_label_create(below), "Below");
		lv_group_focus_obj(below);
		seen[0] = 0;
		run("ui.sheet({title: 'Pick', items: [{id: 'a', label: 'A'}, {id: 'b', label: 'B'},\n"
			"  {id: 'c', label: 'C'}]}, answer => say('sheet ' + answer.id));\n"
			"say('sheet shown');\n");
		(void)said("sheet shown");
		top = lv_display_get_layer_top(aux_lv_window_display(window));
		first = lv_group_get_focused(group);
		check(inside(first, top), "a sheet has the focus");
		for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
			press_key(keys[i]);
			kept = kept && inside(lv_group_get_focused(group), top);
			moved = moved || lv_group_get_focused(group) != first;
		}
		check(kept && moved, full ? "nor does the focus leave it over a full view" :
			"Tab, the arrows and the pad stay in the sheet");
		aux_lv_window_inject_key(window, KEY_LEFTSHIFT, 1);
		for (unsigned i = 0; i < 4; i++) {
			press_key(KEY_TAB);
			kept = kept && inside(lv_group_get_focused(group), top);
		}
		aux_lv_window_inject_key(window, KEY_LEFTSHIFT, 0);
		check(kept, "and so does Shift+Tab");
		press_key(KEY_ESC);
		check(said("sheet cancel") && lv_group_get_focused(group) == below, "the view gets the focus back");
		lv_obj_clean(view);
	}
	lv_obj_delete(view);
}

/* True when the text is in the window that gets new widgets and the keys. */
static bool in_front(const char *text)
{
	return find_label(lv_screen_active(), text) != NULL &&
		lv_obj_get_display(lv_group_get_focused(lv_group_get_default())) == lv_display_get_default();
}

static void test_two_dialogs(void)
{
	seen[0] = 0;
	run("var outer = ui.dialog({title: 'Outer', actions: [{id: 'cancel', label: 'Leave'},\n"
		"  {id: 'ok', label: 'Go'}]}, answer => say('outer ' + answer.id));\n"
		"var inner = ui.dialog({title: 'Inner', actions: [{id: 'cancel', label: 'Back'},\n"
		"  {id: 'ok', label: 'Sure'}]}, answer => say('inner ' + answer.id));\n"
		"say('both shown');\n");
	check(said("both shown") && in_front("Inner"), "a second dialog has the focus");
	answer("Sure", "inner ok");
	check(in_front("Outer"), "the first dialog gets the focus back");
	run("inner = ui.dialog({title: 'Failed'}, answer => say('failed ' + answer.id));\n"
		"outer.close(); sys.call('timer.after', 50, () => say('outer closed'));\n");
	check(said("outer closed") && in_front("Failed"), "a dialog keeps the focus when an older one closes");
	run("inner.close(); sys.call('timer.after', 50, () => say('all closed'));\n");
	check(said("all closed") && !strstr(seen, "failed"), "the second dialog was not answered");
	check(lv_display_get_default() == aux_lv_window_display(window), "the view gets the focus after the last one");
}

static void test_overlays(void)
{
	seen[0] = 0;
	run("ui.shortcut('Ctrl+S', () => say('shortcut'));\n"
		"ui.dialog({title: 'Unsaved', text: 'Save it?', actions: [{id: 'cancel', label: 'Keep'},\n"
		"  {id: 'save', label: 'Save'}]}, answer => say('dialog ' + answer.id + answer.response));\n"
		"say('dialog shown');\n");
	check(!aux_lv_script_ui_key(runtime.ui, KEY_LEFTCTRL, 1) &&
		!aux_lv_script_ui_key(runtime.ui, KEY_S, 1), "a dialog keeps the shortcuts from the view");
	aux_lv_script_ui_keys_reset(runtime.ui);
	answer("Save", "dialog saveaccept");
	run("ui.sheet({title: 'Open with', items: [{id: 'one', label: 'First'}]},\n"
		"  answer => say('sheet ' + answer.id));\n"
		"say('sheet shown');\n");
	answer("First", "sheet one");
	run("overlay = ui.progress({title: 'Copying', maximum: 10, cancellable: true},\n"
		"  answer => say('progress ' + answer.response));\n"
		"overlay.update({value: 4, text: 'Four of ten'});\n"
		"say('progress shown');\n");
	(void)said("progress shown");
	check(click("Cancel"), "a progress dialog can be cancelled");
	check(said("progress cancel"), "the script hears of it");
	run("overlay.update({value: 5});\n");
	run("overlay = ui.dialog({title: 'Gone'}, () => say('closed dialog'));\n"
		"overlay.close(); say('after close');\n");
	check(said("after close") && !strstr(seen, "closed dialog"), "a closed dialog has no answer");
	test_two_dialogs();
}

/* Saves, reads back and says what came back. */
static bool state_kept(const char *activity, bool launcher, int schema, const char *expected)
{
	pkgd_app_set_activity(runtime.app, activity, launcher, schema);
	seen[0] = 0;
	run("var state = app.restoreState(); say(state ? 'state ' + state.row : 'state none');\n");
	return said(expected);
}

static void test_state(void)
{
	ipcbus_value *stored = NULL;
	uint64_t revision;
	bool found = false;
	if (gui_saved_state_restore(runtime.manifest.id, 1, 1, 1, &stored, &revision, &found) < 0) {
		puts("SKIP: no saved state without confd");
		return;
	}
	ipcbus_value_free(stored);
	/* Not read first, as an application that only saves. */
	pkgd_app_set_activity(runtime.app, "main", true, 1);
	run("app.saveState({row: 3}); app.saveState({row: 4});\n");
	check(state_kept("main", true, 1, "state 4"), "the last saved state comes back");
	check(state_kept("other", false, 1, "state none"), "another activity has its own");
	run("app.saveState({row: 7}); app.clearState();\n");
	check(state_kept("other", false, 1, "state none"), "a cleared state is gone");
	check(state_kept("main", true, 1, "state 4"), "and took no other with it");
	pkgd_app_set_activity(runtime.app, "main", true, 1);
	run("app.clearState(); app.clearState(); say('cleared');\n");
	check(said("cleared") && state_kept("main", true, 1, "state none"),
	      "a clear needs no read first, nor anything saved");
	run("app.saveState({row: 5});\n");
	check(state_kept("main", true, 2, "state none"), "a state of another schema is dropped");
	run("app.clearState();\n");
	pkgd_app_set_activity(runtime.app, "other", false, 1);
	run("app.saveState({}); app.clearState();\n");
}

static void test_back(void)
{
	run("nav.push('page');\n");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_HANDLED, "Back leaves a page");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_UNHANDLED, "the first page leaves Back to the host");
	run("var steps = 1; app.on('back', () => steps-- > 0);\nnav.push('page');\n");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_HANDLED, "Back leaves a page without asking");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_HANDLED, "a script takes Back on the first page");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_UNHANDLED, "until it answers false");
	run("app.on('back', () => 1);\n");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_UNHANDLED, "an answer other than true takes nothing");
	run("app.on('back', () => { throw new Error('expected by the test'); });\n");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_UNHANDLED, "nor does a handler that fails");
	run("app.on('back', () => { for (;;) try { for (;;); } catch (error) {} });\n");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_UNHANDLED, "nor one that never answers");
	run("app.on('back', () => false);\nsay('after back');\n");
	check(strstr(seen, "after back") != NULL && !runtime.failed, "the script goes on after that");
	seen[0] = 0;
	run("app.on('back', () => {\n"
		"  for (const call of [() => sys.call('net.http', 'GET', 'http://127.0.0.1/'),\n"
		"    () => app.launch('no.such.app'), () => app.saveState({row: 1}), () => sys.call('conf.get', '/x')])\n"
		"    try { call(); say('waited'); }\n"
		"    catch (error) { say('refused ' + error.errno + ' ' + error.message.includes('timer.after')); }\n"
		"  sys.call('timer.after', 0, () => {\n"
		"    try { app.launch('no.such.app'); } catch (error) { say('later ' + error.errno); } });\n"
		"  return true;\n"
		"});\n");
	check(apphost_back(&runtime) == AUX_LV_APP_BACK_HANDLED, "a refused call does not keep Back from an answer");
	check(strstr(seen, "refused 35 true\nrefused 35 true\nrefused 35 true\nrefused 35 true\n") && !strstr(seen, "waited"),
	      "a call that may wait is refused in Back");
	check(said("later ") && !strstr(seen, "later 35"), "and goes on after it");
	run("app.on('back', () => false);\n");
}

/* Lua stops as JavaScript does, also inside pcall. */
static void test_lua_back(void)
{
	static const struct {
		const char *text;
		bool handled;
	} cases[] = {
		{"app.on('back', function() return true end)\n", true},
		{"app.on('back', function() error('expected by the test') end)\n", false},
		{"app.on('back', function() while true do pcall(function() while true do end end) end end)\n", false},
		{"app.on('back', function() local ok, e = pcall(sys.call, 'app.launch', 'no.such.app')\n"
		 " return not ok and e.errno == 35 and e.message:find('timer.after', 1, true) ~= nil end)\n", true},
		{"app.on('back', function() return true end)\n", true},
	};
	/* Too large for the stack. */
	static apphost_runtime lua;
	ipcbus_value *payload = ipcbus_value_map();

	lua.engine.bus = -1;
	lua.wake_fd = -1;
	script_set_app_apis(&lua.engine, apphost_apis, sizeof(apphost_apis) / sizeof(*apphost_apis), &lua);
	if (!payload || script_lua.init(&lua.engine) < 0) {
		check(false, "a Lua engine for Back is made");
		script_tree_free(payload);
		return;
	}
	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
		ipcbus_value *answer = NULL;
		bool handled = false;

		check(script_lua.eval(&lua.engine, cases[i].text, strlen(cases[i].text), "<back.lua>", false) == 0,
			"a Lua Back handler is set");
		if (script_callback_invoke_timed(&lua.engine, lua.app_callbacks[APP_EVENT_BACK], payload,
						 &answer, APPHOST_BACK_MS) < 0 ||
		    !ipcbus_value_as_bool(answer, &handled))
			handled = false;
		check(handled == cases[i].handled, cases[i].text);
		script_tree_free(answer);
	}
	script_callback_unref(lua.app_callbacks[APP_EVENT_BACK]);
	script_shutdown(&lua.engine);
	script_lua.destroy(&lua.engine);
	script_tree_free(payload);
}

static bool test_touch_seen(const struct window_event *event, void *opaque)
{
	*(uint32_t *)opaque = event->input.slot;
	return true;
}

static void test_touch(void)
{
	const struct window_event event = {
		.version = WINDOW_ABI_VERSION, .type = WINDOW_EVENT_TOUCH_DOWN, .input = {.slot = 3},
	};
	uint32_t slot = 0;
	uint64_t id = 0;
	check(native_host_watch_touch(&runtime, test_touch_seen, &slot, &id) == 0 &&
		apphost_event(&event, &runtime) == AUX_LV_APP_EVENT_CONSUMED && slot == 3,
		"a library sees a touch first and may keep it");
	check(native_host_unwatch_touch(&runtime, id) == 0 &&
		apphost_event(&event, &runtime) == AUX_LV_APP_EVENT_NONE, "an unwatched touch goes on");
}

static bool test_window_seen(const struct window_event *event, void *opaque)
{
	*(uint32_t *)opaque = event->type;
	return true;
}

static void test_window_watch(void)
{
	struct window_event event = {
		.version = WINDOW_ABI_VERSION, .type = WINDOW_EVENT_POINTER_AXIS,
	};
	uint32_t type = 0;
	uint64_t id = 0;
	check(native_host_watch_window(&runtime, test_window_seen, &type, &id) == 0 &&
		apphost_event(&event, &runtime) == AUX_LV_APP_EVENT_CONSUMED &&
		type == WINDOW_EVENT_POINTER_AXIS, "a library sees the wheel and may keep it");
	event.type = WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
	(void)apphost_event(&event, &runtime);
	type = 0;
	event.type = WINDOW_EVENT_KEYBOARD_KEY;
	check(apphost_event(&event, &runtime) == AUX_LV_APP_EVENT_NONE && !type,
		"no key reaches a library once the window lost the focus");
	event.type = WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	(void)apphost_event(&event, &runtime);
	check(native_host_unwatch_touch(&runtime, id) == 0, "a window watch ends");
}

static bool test_window_log(const struct window_event *event, void *opaque)
{
	struct test_window_log *log = opaque;
	if (log->count < 8)
		log->events[log->count++] = *event;
	if (log->unwatch)
		(void)native_host_unwatch_touch(&runtime, log->unwatch);
	return log->take;
}

static int test_window_key(uint32_t code, int32_t value)
{
	const struct window_event event = {
		.version = WINDOW_ABI_VERSION, .type = WINDOW_EVENT_KEYBOARD_KEY,
		.input = {.input_type = EV_KEY, .input_code = code, .input_value = value},
	};
	return apphost_event(&event, &runtime);
}

static int test_window_event(uint32_t type, uint32_t flags)
{
	const struct window_event event = {
		.version = WINDOW_ABI_VERSION, .type = type, .flags = flags,
	};
	return apphost_event(&event, &runtime);
}

/* No key is left pressed in a library, whatever took the events in between. */
static void test_window_keys(void)
{
	struct test_window_log first = {0}, second = {0};
	uint64_t first_id = 0, second_id = 0;
	lv_group_t *previous = lv_group_get_default(), *group = lv_group_create();
	lv_obj_t *field = lv_textarea_create(lv_screen_active());
	check(group && field && native_host_watch_window(&runtime, test_window_log, &first, &first_id) == 0 &&
		native_host_watch_window(&runtime, test_window_log, &second, &second_id) == 0,
		"two libraries watch the window");
	if (!group || !field)
		return;
	lv_group_add_obj(group, field);
	lv_group_set_default(group);
	lv_group_focus_obj(field);
	(void)test_window_key(KEY_A, 1);
	lv_textarea_set_password_mode(field, true);
	(void)test_window_key(KEY_B, 1);
	(void)test_window_key(KEY_B, 2);
	(void)test_window_key(KEY_B, 0);
	(void)test_window_key(KEY_A, 2);
	(void)test_window_key(KEY_A, 0);
	check(first.count == 2 && first.events[0].input.input_value == 1 &&
		first.events[1].input.input_code == KEY_A && !first.events[1].input.input_value,
		"a password field keeps its keys, and an earlier press still gets its release");
	lv_textarea_set_password_mode(field, false);
	first.count = second.count = 0;
	(void)test_window_key(KEY_C, 1);
	first.take = true;
	check(test_window_key(KEY_C, 0) == AUX_LV_APP_EVENT_CONSUMED && second.count == 2,
		"a release that one library takes reaches the others that saw the press");
	check(test_window_key(KEY_D, 1) == AUX_LV_APP_EVENT_CONSUMED && second.count == 2 &&
		test_window_key(KEY_D, 0) == AUX_LV_APP_EVENT_CONSUMED && second.count == 2,
		"a press that one library takes stays with it");
	second.count = 0;
	check(test_window_event(WINDOW_EVENT_KEYBOARD_FOCUS_OUT, 0) == AUX_LV_APP_EVENT_NONE &&
		second.count == 1 && test_window_event(WINDOW_EVENT_ACTIVITY, 0) == AUX_LV_APP_EVENT_NONE &&
		test_window_key(KEY_E, 1) == AUX_LV_APP_EVENT_CONSUMED,
		"no library takes the focus events, and a lost focus-in does not mute the keys");
	second.count = 0;
	check(test_window_event(WINDOW_EVENT_CONFIGURE, WINDOW_EVENT_OVERFLOW) == AUX_LV_APP_EVENT_NONE &&
		second.count == 1 && second.events[0].type == WINDOW_EVENT_KEYBOARD_RESET &&
		(second.events[0].flags & WINDOW_EVENT_OVERFLOW),
		"lost events reach a library as a reset");
	first.count = second.count = 0;
	first.unwatch = first_id;
	first.take = false;
	(void)test_window_event(WINDOW_EVENT_POINTER_AXIS, WINDOW_EVENT_OVERFLOW);
	check(first.count == 1 && second.count == 2 && native_host_unwatch_touch(&runtime, first_id) < 0,
		"a library may end its watch from the watch");
	check(native_host_unwatch_touch(&runtime, second_id) == 0, "the other watch ends");
	lv_group_set_default(previous);
	lv_obj_delete(field);
	lv_group_delete(group);
}

static int test_work(void *opaque, char **result, size_t *length)
{
	(void)opaque;
	*result = strdup("ok");
	*length = 2;
	return 0;
}

static int stop_ends[2] = {-1, -1};

static int test_blocked_work(void *opaque, char **result, size_t *length)
{
	char byte;
	(void)result; (void)length;
	*(bool *)opaque = read(stop_ends[0], &byte, 1) == 1;
	return 0;
}

static void test_stop(void *opaque)
{
	(*(unsigned *)opaque)++;
	(void)write(stop_ends[1], "x", 1);
}

/* One message. */
static const struct {
	uint32_t words[7], original[2], translation[2];
	char text[16];
} catalog = {{0x950412deU, 0, 1, 28, 36, 0, 0}, {4, 44}, {3, 49}, "Open\0Auf"};

typedef struct test_file {
	const char *name;
	const void *data;
	size_t length;
} test_file;

static zip_source_t *test_package(const test_file *files, size_t count)
{
	zip_source_t *target = zip_source_buffer_create(NULL, 0, 0, NULL);
	zip_t *archive = target ? zip_open_from_source(target, ZIP_TRUNCATE, NULL) : NULL;
	bool written = archive != NULL;
	if (target)
		zip_source_keep(target);
	for (size_t i = 0; written && i < count; i++) {
		zip_source_t *source = zip_source_buffer(archive, files[i].data, files[i].length, 0);
		zip_int64_t entry = source ?
			zip_file_add(archive, files[i].name, source, ZIP_FL_ENC_UTF_8) : -1;
		written = entry >= 0 &&
			!zip_set_file_compression(archive, (zip_uint64_t)entry, ZIP_CM_STORE, 0);
	}
	return written && zip_close(archive) == 0 ? target : NULL;
}

/* A service has no window whose host would set the language. */
static void test_headless_language(void)
{
	static const char manifest[] =
		"{\"schema\":1,\"id\":\"org.example.headless\",\"version\":{\"code\":1,\"name\":\"1\"},"
		"\"minimumFramework\":1,\"label\":{\"default\":\"Headless\"},"
		"\"runtime\":{\"kind\":\"script\",\"engine\":\"js\"}}";
	static const char translated[] = "if (tr('Open') !== 'Auf') throw new Error(tr('Open'));\n";
	static const char untranslated[] = "if (tr('Open') !== 'Open') throw new Error(tr('Open'));\n";
	const test_file files[] = {
		{"manifest.json", manifest, sizeof(manifest) - 1U},
		{"scripts/auf.js", translated, sizeof(translated) - 1U},
		{"scripts/open.js", untranslated, sizeof(untranslated) - 1U},
		{"locale/" GUI_I18N_DEFAULT_LOCALE ".mo", &catalog, sizeof(catalog)},
	};
	static apphost_runtime services[2] = {
		{.engine = {.bus = -1}, .args_fd = -1}, {.engine = {.bus = -1}, .args_fd = -1},
	};
	static char data[4096];
	char directory[] = "/tmp/apphost-headless-XXXXXX";
	zip_source_t *package = test_package(files, sizeof(files) / sizeof(*files));
	zip_int64_t length = package && !zip_source_open(package) ?
		zip_source_read(package, data, sizeof(data)) : -1;
	int root = -1, fd = -1;

	if (length > 0 && length < (zip_int64_t)sizeof(data) && mkdtemp(directory))
		root = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (root >= 0)
		fd = openat(root, "archive.zip", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	check(fd >= 0 && write(fd, data, (size_t)length) == length, "a package with a service is made");
	check(apphost_run_headless(root, "/scripts/auf.js", "org.example.headless", NULL, 1000,
			&services[0]) == 0, "a service reads the catalog of its package");
	check(apphost_run_headless(root, "/scripts/open.js", "org.example.headless", NULL, 1000,
			&services[1]) < 0, "and a script that expects no translation fails");
	(void)setlocale(LC_MESSAGES, "C");
	if (length >= 0)
		(void)zip_source_close(package);
	zip_source_free(package);
	if (fd >= 0)
		close(fd);
	if (root >= 0) {
		(void)unlinkat(root, "archive.zip", 0);
		close(root);
		(void)rmdir(directory);
	}
}

static void test_catalogs(void)
{
	static const test_file files[] = {
		{"locale/zz.mo", &catalog, sizeof(catalog)}, {"locale/deeper/yy.mo", &catalog, sizeof(catalog)},
		{"other/xx.mo", &catalog, sizeof(catalog)}, {"locale/.mo", &catalog, sizeof(catalog)},
	};
	zip_source_t *package = test_package(files, sizeof(files) / sizeof(*files));

	runtime.archive = package ? zip_open_from_source(package, ZIP_RDONLY, NULL) : NULL;
	check(runtime.archive != NULL, "a package with catalogs is made");
	if (!runtime.archive)
		return;
	apphost_load_catalogs(&runtime);
	(void)setlocale(LC_MESSAGES, "zz_ZZ");
	check(!strcmp(dgettext(runtime.manifest.id, "Open"), "Auf"),
		"a catalog of the package translates its domain");
	check(!strcmp(dgettext("deeper", "Open"), "Open"), "and no other domain");
	(void)setlocale(LC_MESSAGES, "yy");
	check(!strcmp(dgettext(runtime.manifest.id, "Open"), "Open"),
		"a catalog below a further directory is not taken");
	(void)setlocale(LC_MESSAGES, "xx");
	check(!strcmp(dgettext(runtime.manifest.id, "Open"), "Open"),
		"nor is one outside the locale directory");
	(void)setlocale(LC_MESSAGES, "C");
	zip_discard(runtime.archive);
	runtime.archive = NULL;
}

int main(void)
{
	struct aux_lv_window_create create = {
		.width = 480, .height = 360, .dpi = 160, .title = "apphost",
		.ops = &window_fake_ops, .ops_opaque = &fake, .disable_cursor = true,
	};
	unsigned stops = 0;
	bool stopped = false;
	uint64_t id = 0;
	int pair[2];

	window_fake_init(&fake, 480, 360);
	window = aux_lv_window_create(&create);
	if (!window || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) < 0) {
		puts("FAIL: the test window is made");
		return 1;
	}
	(void)aux_m3_theme_init(aux_lv_window_display(window), SHELL_PREFS_THEME_DARK);
	test_headless_language();
	strcpy(runtime.manifest.id, "org.example.selftest");
	test_catalogs();
	strcpy(runtime.script_name, "/scripts/main.js");
	runtime.script_eng = &script_js;
	runtime.xml = strdup(view);
	runtime.xml_length = strlen(view);
	runtime.script_source = strdup(source);
	runtime.script_length = strlen(source);
	runtime.args_fd = pair[0];
	send_args(pair[1], "/first");
	check(apphost_args_receive(&runtime) == 1 && apphost_args_receive(&runtime) == 0,
		"the launch brings one set of arguments");
	check(native_host_register_apis(&runtime, test_apis, 1, NULL) == 0, "the test log is installed");
	check(pkgd_app_open(runtime.manifest.id, false, "", &runtime.app) == 0, "the package has its API");
	apphost_build((lv_obj_t *)aux_lv_window_screen(window), &runtime);
	check(!runtime.failed && runtime.ui, "the test package is built");
	if (runtime.ui) {
		test_args(pair[1]);
		test_close();
		test_hidden();
		test_timer();
		test_watch();
		check(native_host_submit_work(&runtime, test_work, NULL, "done", &id) == 0 &&
			said("done 0 ok"), "the script gets the result of work");
		test_overlays();
		test_sheet_keys();
		test_sheet_focus();
		test_state();
		test_back();
		test_lua_back();
		test_touch();
		test_window_watch();
		test_window_keys();
		check(pipe2(stop_ends, O_CLOEXEC) == 0 &&
			native_host_set_stop(&runtime, test_stop, &stops) == 0 &&
			native_host_submit_work(&runtime, test_blocked_work, &stopped, "done", &id) == 0,
			"work that blocks is submitted");
	}
	apphost_cleanup(&runtime);
	check(stops && stopped && !runtime.abandoned, "closing stops the work of a library");
	check(send(pair[1], "x", 1, MSG_NOSIGNAL) < 0 && errno == EPIPE,
		"a closed app takes no more arguments");
	aux_lv_window_destroy(window);
	window_fake_fini(&fake);
	printf("apphost-selftest: %u passed, %u failed\n", checks - failures, failures);
	return failures ? 1 : 0;
}
