/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_SERVICE_H
#define AUXINSTALL_SERVICE_H

#include <stddef.h>
#include <stdint.h>

#define AUX_INSTALL_EXEC_PREFIX "exec:"
#define AUX_INSTALL_SHELL_PREFIX "shell,v2,raw:"
#define AUX_INSTALL_AUXFS_COMMAND "auxfs"
#define AUX_INSTALL_COMMAND "auxinstall"
#define AUX_INSTALL_MANIFEST_NAME "AUXINSTALL1.manifest"
#define AUX_INSTALL_AUXFS_MOUNT "/run/auxinstall/files"
#define AUXINSTALL_STATUS_ENDPOINT "auxinstall.status.v1"
#ifndef AUXINSTALL_MOUNT_ENDPOINT
#define AUXINSTALL_MOUNT_ENDPOINT "auxinstall.mount.v1"
#endif
#define AUXINSTALL_CONTROL_ENDPOINT "auxinstall.control.v1"
#define AUXINSTALL_CONTROL_TRAILER_PREFIX "{\"v\":1,\"control\":true,\"exit\":"
#define AUX_INSTALL_STATUS_SOCKET AUXINSTALL_STATUS_ENDPOINT
#define AUX_INSTALL_STATUS_PROTOCOL 1U
#define AUX_INSTALL_STATUS_MAX 4096U

enum aux_install_command {
	AUX_INSTALL_COMMAND_PREFLIGHT = 1,
	AUX_INSTALL_COMMAND_INSTALL = 2,
	AUX_INSTALL_COMMAND_STATUS = 3,
	AUX_INSTALL_COMMAND_RESUME = 4,
	AUX_INSTALL_COMMAND_ABORT = 5,
};

enum aux_install_command_flag {
	AUX_INSTALL_COMMAND_JSON = 1U << 0,
};

/*
 * The command line is transported by the ADB shell_v2 service.  The command
 * grammar is intentionally small and has no shell metacharacters:
 *
 *   auxinstall preflight [--manifest AUXINSTALL1.manifest] [--json]
 *   auxinstall install [--manifest AUXINSTALL1.manifest] [--json]
 *   auxinstall status [--json]
 *   auxinstall resume [--manifest AUXINSTALL1.manifest] [--json]
 *   auxinstall abort [--json]
 *
 * A manifest argument is a provider file name and must equal
 * AUX_INSTALL_MANIFEST_NAME.  Implementations must reject all other paths.
 */
struct aux_install_command_request {
	enum aux_install_command command;
	uint32_t flags;
	const char *manifest_name;
	size_t manifest_name_length;
};

/* Parse argv after the fixed "auxinstall" command. */
int aux_install_command_parse(int argc, const char *const *argv,
	struct aux_install_command_request *request);

/*
 * The localabstract status endpoint accepts one UTF-8 JSON object per line
 * and emits one object per line.  A request is:
 *   {"v":1,"op":"status","install_id":"<uuid>"}
 * The response is:
 *   {"v":1,"ok":true,"install_id":"<uuid>","state":"...",
 *    "event_seq":0,"result":null}
 * Unknown fields are ignored, unknown operations and malformed JSON fail
 * closed.  A server closes the connection after one request.
 */
struct aux_install_status_query {
	const char *install_id;
	size_t install_id_length;
};

int aux_install_status_query_parse(const void *json, size_t length,
	struct aux_install_status_query *query);

#endif
