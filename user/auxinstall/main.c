/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "service.h"

#include <auxinstall/service.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

static int exit_code_for(int error)
{
	if (!error)
		return AUX_INSTALL_EXIT_OK;
	if (error == AUX_INSTALL_E_SIGNATURE || error == AUX_INSTALL_E_KEY ||
		error == AUX_INSTALL_E_FORMAT || error == AUX_INSTALL_E_ROLLBACK)
		return AUX_INSTALL_EXIT_MANIFEST;
	if (error == EACCES || error == EOPNOTSUPP || error == EPERM)
		return AUX_INSTALL_EXIT_POLICY;
	if (error == EBADMSG)
		return AUX_INSTALL_EXIT_VERIFY;
	if (error == EBUSY)
		return AUX_INSTALL_EXIT_BUSY;
	if (error == EALREADY)
		return AUX_INSTALL_EXIT_TRANSACTION;
	if (error == EIO || error == ENODEV || error == ENOENT || error == ETIMEDOUT)
		return AUX_INSTALL_EXIT_IO;
	if (error == EINVAL || error == EOVERFLOW)
		return AUX_INSTALL_EXIT_USAGE;
	return AUX_INSTALL_EXIT_INTERNAL;
}

static int parse_journal_id(struct auxinstall_service *service)
{
	const char *text = service->journal.install_id;
	unsigned output = 0;

	if (strlen(text) != 36)
		return EINVAL;
	for (unsigned index = 0; index < 36; index++) {
		int value;

		if (index == 8 || index == 13 || index == 18 || index == 23) {
			if (text[index] != '-')
				return EINVAL;
			continue;
		}
		value = text[index] >= '0' && text[index] <= '9' ? text[index] - '0' :
			text[index] >= 'a' && text[index] <= 'f' ? text[index] - 'a' + 10 : -1;
		if (value < 0 || (output & 1))
			return EINVAL;
		if (!(output & 1))
			service->manifest.install_id[output / 2] = (uint8_t)(value << 4);
		else
			service->manifest.install_id[output / 2] |= (uint8_t)value;
		output++;
	}
	return output == 32 ? 0 : EINVAL;
}

static int command_parse(int argc, char **argv,
	struct aux_install_command_request *request)
{
	return aux_install_command_parse(argc - 1, (const char *const *)(argv + 1), request);
}

static int status_daemon(void)
{
	static struct sockaddr_un address = {.sun_family = AF_UNIX};
	static struct auxinstall_journal journal;
	static char request[AUX_INSTALL_STATUS_MAX + 1];
	static char response[AUX_INSTALL_STATUS_MAX];
	static char id[37];
	const size_t name_size = sizeof(AUXINSTALL_STATUS_ENDPOINT) - 1;
	int listener, error = 0;

	if (name_size + 1 > sizeof(address.sun_path))
		return EOVERFLOW;
	address.sun_path[0] = 0;
	memcpy(address.sun_path + 1, AUXINSTALL_STATUS_ENDPOINT, name_size);
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (listener < 0)
		return errno;
	if (bind(listener, (struct sockaddr *)&address,
		(socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + name_size)) ||
		listen(listener, 4)) {
		error = errno;
		close(listener);
		return error;
	}
	for (;;) {
		struct ucred peer;
		socklen_t peer_size = sizeof(peer);
		int client = accept(listener, NULL, NULL);
		ssize_t size;

		if (client < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &peer_size) ||
			(peer.uid != 0 && (peer.uid != 2000 || peer.gid != 2000))) {
			close(client);
			continue;
		}
		size = read(client, request, sizeof(request) - 1);
		if (size <= 0 || size >= (ssize_t)sizeof(request) ||
			request[size - 1] != '\n') {
			close(client);
			continue;
		}
		request[size] = 0;
		memset(&journal, 0, sizeof(journal));
		if (auxinstall_journal_open(&journal)) {
			static const char unavailable[] =
				"{\"v\":1,\"ok\":false,\"error\":\"journal\"}\n";
			(void)write(client, unavailable, sizeof(unavailable) - 1);
			close(client);
			continue;
		}
		{
			int length;

			if (journal.sequence)
				strcpy(id, journal.install_id);
			else
				strcpy(id, "00000000-0000-0000-0000-000000000000");
			if (journal.state == AUXINSTALL_TX_ABORTED ||
				journal.state == AUXINSTALL_TX_COMPLETED ||
				journal.state == AUXINSTALL_TX_FAILED)
				length = snprintf(response, sizeof(response),
					"{\"v\":1,\"ok\":true,\"install_id\":\"%s\","
					"\"state\":\"%s\",\"event_seq\":%llu,\"result\":%d}\n",
					id, auxinstall_state_name(journal.state),
					(unsigned long long)journal.sequence, journal.result);
			else
				length = snprintf(response, sizeof(response),
					"{\"v\":1,\"ok\":true,\"install_id\":\"%s\","
					"\"state\":\"%s\",\"event_seq\":%llu,\"result\":null}\n",
					id, auxinstall_state_name(journal.state),
					(unsigned long long)journal.sequence);
			if (length > 0 && (size_t)length < sizeof(response))
				(void)write(client, response, (size_t)length);
		}
		auxinstall_journal_close(&journal);
		close(client);
	}
	close(listener);
	return error ? error : EIO;
}

int main(int argc, char **argv)
{
	struct aux_install_command_request request;
	static struct auxinstall_service service = {
		.device_fd = -1,
		.esp_dir_fd = -1,
		.source_artifact_fd = -1,
	};
	int error, result;
	bool no_final = false;

	if (argc == 2 && !strcmp(argv[1], "--status-daemon"))
		return exit_code_for(status_daemon());
	error = command_parse(argc, argv, &request);
	if (error) {
		service.have_install_id = false;
		auxinstall_emit_result(&service, false, AUX_INSTALL_EXIT_USAGE, "invalid command");
		return AUX_INSTALL_EXIT_USAGE;
	}
	service.command = request.command;
	for (unsigned index = 0; index < AUXINSTALL_MAX_HANDLES; index++)
		service.handles[index] = -1;
	error = auxinstall_journal_open(&service.journal);
	if (error) {
		auxinstall_emit_result(&service, false, AUX_INSTALL_EXIT_TRANSACTION,
			"transaction journal unavailable");
		return AUX_INSTALL_EXIT_TRANSACTION;
	}
	if (request.command == AUX_INSTALL_COMMAND_RESUME)
		service.resume = true;
	if (service.journal.sequence && (request.command == AUX_INSTALL_COMMAND_STATUS ||
		request.command == AUX_INSTALL_COMMAND_ABORT || service.resume)) {
		if (parse_journal_id(&service))
			error = EINVAL;
		else
			service.have_install_id = true;
	}
	if (!error && (request.command == AUX_INSTALL_COMMAND_PREFLIGHT ||
		request.command == AUX_INSTALL_COMMAND_INSTALL || service.resume))
		error = auxinstall_load_manifest(&service, request.manifest_name);
	if (!error && request.command == AUX_INSTALL_COMMAND_PREFLIGHT) {
		auxinstall_emit_step(&service, AUX_INSTALL_STEP_PREFLIGHT,
			AUX_INSTALL_STEP_RUNNING, 0, false);
		error = auxinstall_preflight(&service);
		if (!error) {
			(void)auxinstall_attest(&service, AUX_INSTALL_ATTEST_PREFLIGHT, 0);
			auxinstall_emit_step(&service, AUX_INSTALL_STEP_PREFLIGHT,
				AUX_INSTALL_STEP_DONE, 0, false);
		}
	} else if (!error && request.command == AUX_INSTALL_COMMAND_INSTALL) {
		error = auxinstall_run(&service);
		if (error && service.journal.state == AUXINSTALL_TX_INTERRUPTED)
			no_final = true;
	} else if (!error && request.command == AUX_INSTALL_COMMAND_RESUME) {
		error = auxinstall_run(&service);
		if (error && service.journal.state == AUXINSTALL_TX_INTERRUPTED)
			no_final = true;
	} else if (!error && request.command == AUX_INSTALL_COMMAND_STATUS) {
		error = auxinstall_status_command(&service);
	} else if (!error && request.command == AUX_INSTALL_COMMAND_ABORT) {
		error = auxinstall_abort(&service);
	}
	if (!no_final) {
		result = exit_code_for(error);
		if (service.have_install_id && (request.command == AUX_INSTALL_COMMAND_INSTALL ||
			request.command == AUX_INSTALL_COMMAND_RESUME ||
			request.command == AUX_INSTALL_COMMAND_PREFLIGHT))
			(void)auxinstall_attest(&service, AUX_INSTALL_ATTEST_RESULT, result);
		if (request.command == AUX_INSTALL_COMMAND_ABORT && !error)
			result = AUX_INSTALL_EXIT_OK;
		auxinstall_emit_result(&service, !result, result, error ? "command failed" : NULL);
	} else {
		result = AUX_INSTALL_EXIT_IO;
	}
	if (service.device_fd >= 0)
		close(service.device_fd);
	if (service.esp_dir_fd >= 0)
		close(service.esp_dir_fd);
	free(service.manifest_bytes);
	auxinstall_journal_close(&service.journal);
	return result;
}
