// SPDX-License-Identifier: LGPL-3.0-or-later

#include <errno.h>
#include <gui/wm-client.h>
#include <linux/input-event-codes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool desktop_smoke_pid(const char *text, pid_t *pid)
{
	char *end;
	long value;

	if (!text || !*text)
		return false;
	errno = 0;
	value = strtol(text, &end, 10);
	if (errno || *end || value <= 0 || value > INT32_MAX)
		return false;
	*pid = (pid_t)value;
	return true;
}

static bool desktop_smoke_denied(int result, int error)
{
	return result < 0 && (error == EACCES || error == EPERM);
}

int desktop_smoke_authorization_main(int argc, char **argv)
{
	struct wm_window_info *tasks;
	pid_t calculator_pid;
	uint32_t id = 0;
	uint64_t birth = 0;
	bool found = false;
	unsigned int retry;
	size_t count, index;
	int send_result, send_error, activate_result, activate_error;

	if (argc != 2 || !desktop_smoke_pid(argv[1], &calculator_pid)) {
		fprintf(stderr, "desktop smoke: invalid calculator pid\n");
		return 86;
	}
	tasks = calloc(WM_SCENE_TASK_MAX, sizeof(*tasks));
	if (!tasks) {
		fprintf(stderr, "desktop smoke: task allocation failed\n");
		return 86;
	}
	for (retry = 0; retry < 100 && !found; retry++) {
		count = 0;
		if (gui_wm_client_scene_tasks(WM_BUS_PATH, tasks,
				WM_SCENE_TASK_MAX, &count) == 0) {
			for (index = 0; index < count; index++) {
				if (strcmp(tasks[index].title, "Calculator") ||
				    tasks[index].owner_pid != calculator_pid ||
				    !tasks[index].id || !tasks[index].birth)
					continue;
				id = tasks[index].id;
				birth = tasks[index].birth;
				found = true;
				break;
			}
		}
		if (!found)
			usleep(100000);
	}
	if (!found) {
		fprintf(stderr, "desktop smoke: calculator window not found in Scene\n");
		free(tasks);
		return 86;
	}
	errno = 0;
	send_result = gui_wm_client_send_key(WM_BUS_PATH, id, birth, KEY_1, true);
	send_error = errno;
	errno = 0;
	activate_result = gui_wm_client_activate(WM_BUS_PATH, id, birth);
	activate_error = errno;
	free(tasks);
	if (!desktop_smoke_denied(send_result, send_error) ||
	    !desktop_smoke_denied(activate_result, activate_error)) {
		printf("DESKTOP_SMOKE_UNAUTHORIZED_WM_ACCEPTED\n");
		return 86;
	}
	printf("DESKTOP_SMOKE_UNAUTHORIZED_WM_REJECTED\n");
	return 0;
}
