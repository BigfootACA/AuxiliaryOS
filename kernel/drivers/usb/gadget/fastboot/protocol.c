/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <string.h>
#include "fastboot.h"

static uint64_t fastboot_token_counter;

static int reply(fastboot_session *s, const char *prefix, const char *text)
{
	char response[FASTBOOT_REPLY_MAX];
	int n = snprintf(response, sizeof(response), "%s%s", prefix, text ?: "");
	if (n < 0 || (size_t)n >= sizeof(response))
		return EOVERFLOW;
	return s->reply(s->reply_private, response, (size_t)n);
}

static const char *detail(fastboot_session *s, int error)
{
	const char *text = NULL;
	if (s->backend->last_error)
		text = s->backend->last_error(s->backend->private);
	return text && text[0] ? text : strerror(error);
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int parse_size(const char *text, uint64_t *value)
{
	uint64_t result = 0;
	int digit;
	for (unsigned i = 0; i < 8; i++) {
		if ((digit = hex_digit(text[i])) < 0)
			return EINVAL;
		if (result > (UINT64_MAX - (unsigned)digit) / 16)
			return EOVERFLOW;
		result = result * 16 + (unsigned)digit;
	}
	if (text[8])
		return EINVAL;
	*value = result;
	return 0;
}

static bool command_word(const char *text, const char *word)
{
	size_t length = strlen(word);
	return !strncmp(text, word, length) &&
		(text[length] == 0 || text[length] == ' ' ||
		 text[length] == '\t');
}

void fastboot_session_init(fastboot_session *s, const fastboot_backend *backend,
			    bool install_mode, fastboot_reply_fn reply_fn,
			    void *private)
{
	memset(s, 0, sizeof(*s));
	s->backend = backend;
	s->install_mode = install_mode;
	s->reply = reply_fn;
	s->reply_private = private;
}

void fastboot_session_authorize(fastboot_session *s,
				const char *const *allowlist, size_t count)
{
	s->allowlist = allowlist;
	s->allowlist_count = count;
	s->allowlist_set = true;
}

int fastboot_session_abort(fastboot_session *s)
{
	uint64_t token;
	bool active;
	if (!s)
		return EINVAL;
	active = s->downloading || s->ready || s->cleanup_token ||
		s->staged_token;
	token = s->cleanup_token ? s->cleanup_token : s->staged_token;
	s->downloading = false;
	s->ready = false;
	s->expected = 0;
	s->received = 0;
	s->partition[0] = 0;
	s->staged_token = 0;
	if (active && s->backend && s->backend->download_abort) {
		int error = s->backend->download_abort(s->backend->private, token);
		s->cleanup_token = error ? token : 0;
		return error;
	}
	return 0;
}

int fastboot_session_discard(fastboot_session *s)
{
	uint64_t token;
	bool active;
	if (!s)
		return EINVAL;
	active = s->downloading || s->ready || s->cleanup_token ||
		s->staged_token;
	token = s->cleanup_token ? s->cleanup_token : s->staged_token;
	s->downloading = false;
	s->ready = false;
	s->expected = 0;
	s->received = 0;
	s->partition[0] = 0;
	s->staged_token = 0;
	if (active && s->backend && s->backend->download_abort) {
		int error = s->backend->download_abort(s->backend->private, token);
		s->cleanup_token = error ? token : 0;
		return error;
	}
	return 0;
}

void fastboot_session_clear(fastboot_session *s)
{
	if (!s)
		return;
	s->allowlist = NULL;
	s->allowlist_count = 0;
	s->allowlist_set = false;
	s->downloading = false;
	s->ready = false;
	s->expected = 0;
	s->received = 0;
	s->partition[0] = 0;
	s->staged_token = 0;
	s->cleanup_token = 0;
	s->disconnecting = false;
}

bool fastboot_session_partition_allowed(fastboot_session *s, const char *name)
{
	bool allowed;
	if (s->lock)
		s->lock(s->lock_private);
	allowed = s->allowlist_set &&
		fastboot_partition_allowed(name, s->allowlist, s->allowlist_count);
	if (s->unlock)
		s->unlock(s->lock_private);
	return allowed;
}

int fastboot_data(fastboot_session *s, const void *data, size_t length)
{
	int error = 0;
	if (!s)
		return EINVAL;
	if (!s->backend || !s->reply)
		return EINVAL;
	if (!s->downloading)
		return EINVAL;
	if (s->received > s->expected)
		return EINVAL;
	if (length > s->expected - s->received)
		goto fail_overrun;
	if (!s->backend->download_data)
		goto fail;
	if ((error = s->backend->download_data(s->backend->private, data, length,
					       s->staged_token)))
		goto fail_error;
	s->received += length;
	if (s->received != s->expected)
		return 0;
	if (!s->backend->download_end)
		goto fail;
	if ((error = s->backend->download_end(s->backend->private,
					      s->staged_token, s->expected)))
		goto fail_error;
	s->downloading = false;
	s->ready = true;
	return reply(s, "OKAY", "");
fail_error:
	{
		const char *message = detail(s, error);
		fastboot_session_abort(s);
		return reply(s, "FAIL", message);
	}
fail_overrun:
	fastboot_session_abort(s);
	return reply(s, "FAIL", "download overrun");
fail:
	fastboot_session_abort(s);
	return reply(s, "FAIL", "download unsupported");
}

int fastboot_command(fastboot_session *s, const void *command, size_t length)
{
	char text[FASTBOOT_COMMAND_MAX], value[512];
	const char *arg;
	uint64_t size;
	int error = 0;
	if (!s || !s->backend || !s->reply || length >= sizeof(text))
		return EINVAL;
	if (memchr(command, 0, length))
		return reply(s, "FAIL", "invalid command");
	memcpy(text, command, length);
	text[length] = 0;
	if (strlen(text) != length)
		return reply(s, "FAIL", "invalid command");
	if (s->downloading)
		return reply(s, "FAIL", "download in progress");
	if (!strncmp(text, "getvar:", 7)) {
		arg = text + 7;
		if (!strcmp(arg, "version")) {
			strcpy(value, "0.4");
			return reply(s, "OKAY", value);
		}
		if (!s->backend->getvar)
			return reply(s, "FAIL", "unknown variable");
		error = s->backend->getvar(s->backend->private, arg, value,
					    sizeof(value));
		return error ? reply(s, "FAIL", detail(s, error)) :
			reply(s, "OKAY", value);
	}
	if (!strcmp(text, "devices")) {
		return reply(s, "FAIL", "devices is a host command");
	}
	if (!strncmp(text, "download:", 9)) {
		if (s->cleanup_token) {
			int cleanup = s->backend->download_abort ?
				s->backend->download_abort(s->backend->private,
							   s->cleanup_token) : 0;
			if (cleanup)
				return reply(s, "FAIL", "cleanup pending");
			s->cleanup_token = 0;
		}
		if (s->downloading || s->ready) {
			int cleanup = fastboot_session_abort(s);
			if (cleanup)
				return reply(s, "FAIL", detail(s, cleanup));
		}
		if (!s->install_mode)
			return reply(s, "FAIL", "installation mode required");
		if (parse_size(text + 9, &size) || !size ||
		    size > FASTBOOT_DOWNLOAD_MAX)
			return reply(s, "FAIL", "invalid download size");
		if (!s->backend->download_begin || !s->backend->download_data ||
		    !s->backend->download_end)
			return reply(s, "FAIL", "unsupported");
		s->staged_token = ++fastboot_token_counter;
		if (!s->staged_token)
			s->staged_token = ++fastboot_token_counter;
		error = s->backend->download_begin(s->backend->private, size,
						  s->staged_token);
		if (error) {
			const char *message = detail(s, error);
			fastboot_session_abort(s);
			return reply(s, "FAIL", message);
		}
		s->expected = size;
		s->received = 0;
		s->ready = false;
		s->downloading = true;
		return reply(s, "DATA", text + 9);
	}
	if (!strncmp(text, "flash:", 6)) {
		arg = text + 6;
		if (!s->ready || !arg[0] || strlen(arg) >= sizeof(s->partition))
			return reply(s, "FAIL", "no downloaded image");
		if (!s->allowlist_set ||
		    !fastboot_session_partition_allowed(s, arg))
			return reply(s, "FAIL", "partition not authorized");
		strcpy(s->partition, arg);
		{
			uint64_t token = s->staged_token;
		error = s->backend->flash ? s->backend->flash(s->backend->private,
							     arg, token,
							     s->expected) :
			ENOTSUP;
		s->ready = false;
		s->staged_token = 0;
		if (error && s->backend->download_abort) {
			int abort_error = s->backend->download_abort(
				s->backend->private, token);
			if (abort_error)
				s->cleanup_token = token;
		}
		}
		return error ? reply(s, "FAIL", detail(s, error)) :
			reply(s, "OKAY", "");
	}
	if (!strncmp(text, "erase:", 6)) {
		if (!s->install_mode)
			return reply(s, "FAIL", "installation mode required");
		if (!text[6])
			return reply(s, "FAIL", "invalid partition");
		if (!fastboot_session_partition_allowed(s, text + 6))
			return reply(s, "FAIL", "protected partition");
		error = s->backend->erase ? s->backend->erase(s->backend->private,
						       text + 6) : ENOTSUP;
		return error ? reply(s, "FAIL", detail(s, error)) :
			reply(s, "OKAY", "");
	}
	if (!strncmp(text, "oem ", 4)) {
		value[0] = 0;
		if (!s->backend->oem)
			return reply(s, "FAIL", "oem unsupported");
		if (command_word(text + 4, "install-manifest")) {
			s->ready = false;
			s->partition[0] = 0;
		}
		error = s->backend->oem(s->backend->private, text + 4, value,
					sizeof(value), s->staged_token);
		if (command_word(text + 4, "install-manifest")) {
			if (error)
				fastboot_session_abort(s);
			else
				s->staged_token = 0;
		} else if (command_word(text + 4, "image-sha256") && error) {
			fastboot_session_abort(s);
		}
		if (!error && !strcmp(text + 4, "status")) {
			char *line = value, *next;
			while ((next = strchr(line, '\n'))) {
				*next++ = 0;
				if (*line && (error = reply(s, "INFO", line)))
					return error;
				line = next;
			}
			if (*line && (error = reply(s, "INFO", line)))
				return error;
			return reply(s, "OKAY", "");
		}
		return error ? reply(s, "FAIL", value[0] ? value : strerror(error)) :
			reply(s, "OKAY", value);
	}
	if (!strncmp(text, "reboot", 6) && (!text[6] || text[6] == '-')) {
		error = s->backend->reboot ? s->backend->reboot(s->backend->private,
						       text + (text[6] ? 7 : 6)) : ENOTSUP;
		return error ? reply(s, "FAIL", strerror(error)) : reply(s, "OKAY", "");
	}
	return reply(s, "FAIL", "unknown command");
}
