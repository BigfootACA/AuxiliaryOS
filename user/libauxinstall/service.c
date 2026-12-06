// SPDX-License-Identifier: LGPL-3.0-or-later
#include <auxinstall/errors.h>
#include <auxinstall/service.h>
#include <string.h>

int aux_install_command_parse(int argc, const char *const *argv,
	struct aux_install_command_request *request)
{
	static const char *const commands[] = {"preflight", "install", "status", "resume", "abort"};
	struct aux_install_command_request parsed = {0};
	int manifest_option = 0;

	if (!request)
		return AUX_INSTALL_E_ARGUMENT;
	*request = parsed;
	if (argc < 1 || !argv || !argv[0])
		return AUX_INSTALL_E_ARGUMENT;
	for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
		if (!strcmp(argv[0], commands[i])) {
			parsed.command = i + 1;
			break;
		}
	}
	if (!parsed.command)
		return AUX_INSTALL_E_FORMAT;
	if (parsed.command == AUX_INSTALL_COMMAND_PREFLIGHT ||
	    parsed.command == AUX_INSTALL_COMMAND_INSTALL ||
	    parsed.command == AUX_INSTALL_COMMAND_RESUME) {
		parsed.manifest_name = AUX_INSTALL_MANIFEST_NAME;
		parsed.manifest_name_length = sizeof(AUX_INSTALL_MANIFEST_NAME) - 1;
	}
	for (int i = 1; i < argc; i++) {
		const char *arg = argv[i];

		if (!arg)
			return AUX_INSTALL_E_ARGUMENT;
		if (!strcmp(arg, "--json") && !(parsed.flags & AUX_INSTALL_COMMAND_JSON)) {
			parsed.flags |= AUX_INSTALL_COMMAND_JSON;
		} else if (!strcmp(arg, "--manifest") && parsed.manifest_name && !manifest_option &&
			   ++i < argc && argv[i] && !strcmp(argv[i], AUX_INSTALL_MANIFEST_NAME)) {
			manifest_option = 1;
		} else {
			return AUX_INSTALL_E_FORMAT;
		}
	}
	*request = parsed;
	return AUX_INSTALL_OK;
}
