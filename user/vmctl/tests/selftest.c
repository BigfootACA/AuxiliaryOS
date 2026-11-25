// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../vmctl.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <ipcbus.h>

#define SERVICE "/vmctl-selftest"

static unsigned int passed, failed;
static volatile sig_atomic_t server_stop;

static void check(bool condition, const char *name)
{
	if (condition)
		passed++;
	else {
		failed++;
		fprintf(stderr, "vmctl selftest: FAIL: %s\n", name);
	}
}

static void stop_server(int signal_number)
{
	(void)signal_number;
	server_stop = 1;
}

static int reply_map(ipcbus_call *call, ipcbus_value *value)
{
	int error = ipcbus_reply(call, 0, value) < 0 ? errno : 0;

	ipcbus_value_free(value);
	return error ? -error : 0;
}

static int list_method(int bus, ipcbus_call *call,
			      const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	ipcbus_value *items = ipcbus_value_array();
	ipcbus_value *item = ipcbus_value_map();
	(void)bus;
	(void)message;
	(void)data;
	if (!value || !items || !item)
		goto oom;
	ipcbus_value_set(item, "path", ipcbus_value_string(SERVICE "/vms/1"));
	ipcbus_value_set(item, "instance", ipcbus_value_int(1));
	ipcbus_value_append(items, item);
	ipcbus_value_set(value, "items", items);
	ipcbus_value_set(value, "next", ipcbus_value_null());
	ipcbus_value_set(value, "epoch", ipcbus_value_int(7));
	ipcbus_value_set(value, "revision", ipcbus_value_int(1));
	return reply_map(call, value);
oom:
	ipcbus_value_free(value);
	ipcbus_value_free(items);
	ipcbus_value_free(item);
	return -ENOMEM;
}

static int create_method(int bus, ipcbus_call *call,
				const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	ipcbus_view images = ipcbus_view_get(message->value, "images");
	(void)bus;
	(void)data;
	if (ipcbus_view_fd(ipcbus_view_get(images, "kernel")) < 0)
		return -EINVAL;
	if (!value)
		return -ENOMEM;
	ipcbus_value_set(value, "vm", ipcbus_value_string(SERVICE "/vms/1"));
	ipcbus_value_set(value, "epoch", ipcbus_value_int(7));
	ipcbus_value_set(value, "instance", ipcbus_value_int(1));
	ipcbus_value_set(value, "operation",
			ipcbus_value_string(SERVICE "/operations/1"));
	return reply_map(call, value);
}

static int operation_method(int bus, ipcbus_call *call,
				    const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	(void)bus;
	(void)message;
	(void)data;
	if (!value)
		return -ENOMEM;
	ipcbus_value_set(value, "operation",
			ipcbus_value_string(SERVICE "/operations/1"));
	return reply_map(call, value);
}

static int console_method(int bus, ipcbus_call *call,
				  const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	int sockets[2];
	(void)bus;
	(void)message;
	(void)data;
	if (!value || socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) < 0) {
		ipcbus_value_free(value);
		return -errno;
	}
	(void)!write(sockets[1], "console\n", 8);
	close(sockets[1]);
	ipcbus_value_set(value, "stream", ipcbus_value_fd(sockets[0]));
	if (ipcbus_reply(call, 0, value) < 0) {
		int error = errno;
		close(sockets[0]);
		ipcbus_value_free(value);
		return -error;
	}
	ipcbus_value_free(value);
	close(sockets[0]);
	return 0;
}

static void server_loop(int ready, int stop)
{
	struct sigaction action = { .sa_handler = stop_server };
	int bus = ipcbus_create();
	ipcbus_value *info;
	ipcbus_value *status;
	int handles[8], count = 0, status_handle;

	sigemptyset(&action.sa_mask);
	sigaction(SIGTERM, &action, NULL);
	sigaction(SIGINT, &action, NULL);
	if (bus < 0)
		_exit(2);
	(void)ipcbus_set_mode(bus, 0777);
	handles[count++] = ipcbus_create_method(bus, SERVICE, "List",
						list_method, NULL);
	handles[count++] = ipcbus_create_method(bus, SERVICE, "Create",
						create_method, NULL);
		handles[count++] = ipcbus_create_property(bus, SERVICE, "Info",
						IPCBUS_PROP_READONLY, NULL, NULL, NULL);
		info = ipcbus_value_map();
		ipcbus_value_set(info, "version", ipcbus_value_int(1));
		ipcbus_value_set(info, "epoch", ipcbus_value_int(7));
		ipcbus_value_set(info, "platform_generation", ipcbus_value_int(3));
		ipcbus_value_set(info, "ready", ipcbus_value_bool(true));
		ipcbus_value_set(info, "features", ipcbus_value_array());
	(void)ipcbus_property_set(handles[2], info);
		ipcbus_value_free(info);
		status_handle = ipcbus_create_property(bus, SERVICE "/vms/1", "Status",
				IPCBUS_PROP_READONLY, NULL, NULL, NULL);
		status = ipcbus_value_map();
		ipcbus_value_set(status, "epoch", ipcbus_value_int(7));
		ipcbus_value_set(status, "instance", ipcbus_value_int(1));
		ipcbus_value_set(status, "revision", ipcbus_value_int(1));
		ipcbus_value_set(status, "state", ipcbus_value_string("stopped"));
		(void)ipcbus_property_set(status_handle, status);
		ipcbus_value_free(status);
		handles[count++] = ipcbus_create_method(bus, SERVICE "/vms/1",
						"Start", operation_method, NULL);
		handles[count++] = ipcbus_create_method(bus, SERVICE "/vms/1",
						"Stop", operation_method, NULL);
		handles[count++] = ipcbus_create_method(bus, SERVICE "/vms/1",
						"Console", console_method, NULL);
		(void)!write(ready, "x", 1);
		close(ready);
		while (!server_stop && ipcbus_poll(bus, 100) >= 0)
			;
		close(stop);
		for (int i = 0; i < count; i++)
			if (handles[i] >= 0)
				ipcbus_close(handles[i]);
		ipcbus_destroy(bus);
		_exit(0);
}

static int start_server(int *stop)
{
	int ready[2], control[2];
	pid_t pid;
	char byte;

	if (pipe(ready) < 0 || pipe(control) < 0)
		return -1;
	pid = fork();
	if (pid < 0)
		return -1;
	if (!pid) {
		close(ready[0]);
		close(control[1]);
		server_loop(ready[1], control[0]);
	}
	close(ready[1]);
	close(control[0]);
	if (read(ready[0], &byte, 1) != 1) {
		kill(pid, SIGTERM);
		close(ready[0]);
		close(control[1]);
		waitpid(pid, NULL, 0);
		return -1;
	}
	close(ready[0]);
	*stop = control[1];
	return pid;
}

int main(void)
{
	struct vmctl_context context = {
		.service = SERVICE,
		.timeout_ms = 1000,
	};
	char image[] = "/tmp/vmctl-image-XXXXXX";
	char *list[] = { "list" };
	char *create[] = { "create", "guest", image, "--memory", "2M",
			   "--hold-ms", "100" };
	char *start[] = { "start", "1" };
	char *console[] = { "console", "1" };
	int image_fd, stop_fd, server, input[2], saved_stdin, saved_stdout;
	int child_status;
	pid_t creator;

	server = start_server(&stop_fd);
	check(server > 0, "start fake vmmgrd");
	if (server <= 0)
		return 1;
	context.bus = ipcbus_create();
	check(context.bus >= 0, "open client bus");
	image_fd = mkstemp(image);
	check(image_fd >= 0 && write(image_fd, "kernel", 6) == 6,
		  "create kernel image");
	close(image_fd);
	check(vmctl_dispatch(&context, 1, list) == 0, "list VM");
	check(vmctl_dispatch(&context, 2,
			(char *[]){ "list", "extra" }) == 2,
		  "reject list operands");
	creator = fork();
	if (!creator) {
		int child_bus = ipcbus_create();
		int child_result;

		context.bus = child_bus;
		child_result = vmctl_dispatch(&context, 7, create);
		ipcbus_destroy(child_bus);
		_exit(child_result);
	}
	check(creator > 0, "start creator client");
	if (creator > 0) {
		waitpid(creator, &child_status, 0);
		check(WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0,
		      "create VM while holding owner lease");
	}
	check(vmctl_dispatch(&context, 2, start) == 0, "start VM");
	check(vmctl_dispatch(&context, 2, (char *[]){ "start", "99" }) == 1,
		  "reject unknown start VM");
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "stop", "1", "--timeout", "100" }) == 0,
		  "stop VM");
	check(vmctl_dispatch(&context, 2, (char *[]){ "stop", "99" }) == 1,
		  "reject unknown stop VM");
	check(pipe(input) == 0 && write(input[1], "", 0) == 0,
		  "prepare console input");
	close(input[1]);
	saved_stdin = dup(STDIN_FILENO);
	saved_stdout = dup(STDOUT_FILENO);
	dup2(input[0], STDIN_FILENO);
	dup2(open("/dev/null", O_WRONLY), STDOUT_FILENO);
	check(vmctl_dispatch(&context, 2, console) == 0, "attach console");
	dup2(saved_stdin, STDIN_FILENO);
	dup2(saved_stdout, STDOUT_FILENO);
	close(saved_stdin);
	close(saved_stdout);
	close(input[0]);
	context.json = true;
	check(vmctl_dispatch(&context, 2, console) == 2,
		  "reject JSON console output");
	context.json = false;
	check(vmctl_dispatch(&context, 1, (char *[]){ "create" }) == 2,
		  "reject incomplete create");
	check(vmctl_dispatch(&context, 1, (char *[]){ "unknown" }) == 2,
		  "reject unknown command");
	check(vmctl_dispatch(&context, 1, (char *[]){ "start", }) == 2,
		  "reject missing command argument");
	ipcbus_destroy(context.bus);
	unlink(image);
	close(stop_fd);
	kill(server, SIGTERM);
	waitpid(server, NULL, 0);
	printf("vmctl self test: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
