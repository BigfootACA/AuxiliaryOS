// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "usb-adb"
#include "adb.h"
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/fs/filesystem.h>
#include <kernel/net/socket.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <auxinstall/service.h>

static int adb_local_address(const char *destination, socket_address *address)
{
	struct sockaddr_un un = { .sun_family = AF_UNIX };
	const char *name;
	size_t length;
	bool abstract;

	if (!strncmp(destination, ADB_LOCAL_ABSTRACT,
		     sizeof(ADB_LOCAL_ABSTRACT) - 1)) {
		name = destination + sizeof(ADB_LOCAL_ABSTRACT) - 1;
		abstract = true;
	} else if (!strncmp(destination, ADB_LOCAL_FILESYSTEM,
			    sizeof(ADB_LOCAL_FILESYSTEM) - 1)) {
		name = destination + sizeof(ADB_LOCAL_FILESYSTEM) - 1;
		abstract = false;
	} else {
		return ENOTSUP;
	}
	length = strlen(name);
	if (!length || length > ADB_SOCKET_NAME_SIZE)
		return EINVAL;
	if (abstract) {
		un.sun_path[0] = 0;
		memcpy(un.sun_path + 1, name, length);
		address->length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) +
					       1U + length);
	} else {
		memcpy(un.sun_path, name, length);
		un.sun_path[length] = 0;
		address->length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) +
					       length + 1U);
	}
	memcpy(address->data, &un, address->length);
	return 0;
}

static int adb_local_error(adb_session *s, int error)
{
	char message[96];
	int length;

	length = snprintf(message, sizeof(message), "FAIL: localreserved is unsupported\n");
	if (length < 0)
		return error;
	if ((size_t)length >= sizeof(message))
		length = sizeof(message) - 1U;
	(void)adb_stream_write(s, message, (size_t)length);
	return error;
}

static int adb_local_status_owner(socket *sock)
{
	struct ucred peer;
	socklen_t length = sizeof(peer);
	socket_buffer value = { .address = (uintptr_t)&peer, .length = sizeof(peer) };
	int r = socket_getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &value, &length);

	if (r)
		return r;
	return length == sizeof(peer) && !peer.uid ? 0 : EACCES;
}

int adb_local_service(adb_session *s)
{
	socket_address address = { 0 };
	file *stream = NULL;
	socket *sock;
	bool status = !strcmp(s->destination,
			      ADB_LOCAL_ABSTRACT AUXINSTALL_STATUS_ENDPOINT);
	int r;

	if (!strncmp(s->destination, ADB_LOCAL_RESERVED,
		     sizeof(ADB_LOCAL_RESERVED) - 1))
		return adb_local_error(s, ENOTSUP);
	r = adb_local_address(s->destination, &address);
	if (r)
		return r;
	r = socket_create_file(AF_UNIX, SOCK_STREAM, 0, &stream);
	if (r)
		return r;
	sock = socket_from_file(stream);
	r = socket_connect(sock, &address, status ? SOCK_NONBLOCK : 0);
	if (!r && status)
		r = adb_local_status_owner(sock);
	if (!r)
		r = adb_bridge_stream(s, stream);
	file_unref(stream);
	return r;
}
