// SPDX-License-Identifier: LGPL-3.0-or-later

#include <ctype.h>
#include <endian.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <hivex.h>
#include <ipcbus.h>
#include <limits.h>
#include <regedit.h>
#include <script/script.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define REG_MAX_DEPTH 512U
#define REG_MAX_VALUE 16344U

static const char *map_string(const ipcbus_value *map, const char *name)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value ? ipcbus_value_as_string(value, NULL) : NULL;
}

static int map_set_string(ipcbus_value *map, const char *name, const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	return item && ipcbus_value_set(map, name, item) == 0 ? 0 : -1;
}

static int map_set_int(ipcbus_value *map, const char *name, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	return item && ipcbus_value_set(map, name, item) == 0 ? 0 : -1;
}

static int map_set_bool(ipcbus_value *map, const char *name, bool value)
{
	ipcbus_value *item = ipcbus_value_bool(value);

	return item && ipcbus_value_set(map, name, item) == 0 ? 0 : -1;
}

static int map_set_blob(ipcbus_value *map, const char *name,
			       const void *data, size_t length)
{
	ipcbus_value *item = ipcbus_value_blob(data, length);

	return item && ipcbus_value_set(map, name, item) == 0 ? 0 : -1;
}

static char *hex_text(const void *data, size_t length)
{
	const uint8_t *bytes = data;
	char *text;

	if (length > (SIZE_MAX - 1U) / 3U)
		return errno = EOVERFLOW, NULL;
	text = malloc(length * 3U + 1U);
	if (!text)
		return NULL;
	for (size_t i = 0; i < length; i++)
		sprintf(text + i * 3U, i ? " %02x" : "%02x", bytes[i]);
	return text;
}

static int append_text(char **buffer, size_t *length, size_t *capacity,
			const void *data, size_t count)
{
	char *next;

	if (count > SIZE_MAX - *length - 1U)
		return errno = EOVERFLOW, -1;
	if (*length + count + 1U > *capacity) {
		size_t wanted = *length + count + 1U;

		*capacity = *capacity ? *capacity : 64U;
		while (*capacity < wanted) {
			if (*capacity > SIZE_MAX / 2U)
				return errno = EOVERFLOW, -1;
			*capacity *= 2U;
		}
		next = realloc(*buffer, *capacity);
		if (!next)
			return -1;
		*buffer = next;
	}
	memcpy(*buffer + *length, data, count);
	*length += count;
	(*buffer)[*length] = 0;
	return 0;
}

static char *multi_plain_text(const void *data, size_t length)
{
	char *quoted, *plain = NULL;
	size_t used = 0, capacity = 0;
	const char *cursor;

	quoted = regedit_multi_text(data, length);
	if (!quoted)
		return NULL;
	cursor = quoted;
	while (*cursor) {
		char *part = NULL;
		size_t part_length = 0, part_capacity = 0;

		if (*cursor++ != '"')
			goto invalid;
		if (!part)
			part = strdup("");
		if (!part)
			goto invalid;
		while (*cursor && *cursor != '"') {
			char character = *cursor++;

			if (character == '\\') {
				switch (*cursor++) {
				case 'n':
					character = '\n';
					break;
				case 'r':
					character = '\r';
					break;
				case 't':
					character = '\t';
					break;
				case '\\':
					character = '\\';
					break;
				case '"':
					character = '"';
					break;
				default:
					goto invalid_part;
				}
			}
			if (append_text(&part, &part_length, &part_capacity,
					&character, 1) < 0)
				goto invalid_part;
		}
		if (*cursor++ != '"')
			goto invalid_part;
		if (used && append_text(&plain, &used, &capacity, "\n", 1) < 0)
			goto invalid_part;
		if (append_text(&plain, &used, &capacity, part, part_length) < 0)
			goto invalid_part;
		free(part);
		if (*cursor == '\n')
			cursor++;
		continue;
invalid_part:
		free(part);
		goto invalid;
	}
	free(quoted);
	if (!plain)
		plain = strdup("");
	return plain;
invalid:
	free(quoted);
	free(plain);
	errno = EINVAL;
	return NULL;
}

static int append_quoted(char **buffer, size_t *length, size_t *capacity,
			 const char *text)
{
	if (append_text(buffer, length, capacity, "\"", 1) < 0)
		return -1;
	for (const char *cursor = text; *cursor; cursor++) {
		const char *escape = NULL;

		switch (*cursor) {
		case '\\':
			escape = "\\\\";
			break;
		case '"':
			escape = "\\\"";
			break;
		case '\r':
			escape = "\\r";
			break;
		case '\t':
			escape = "\\t";
			break;
		}
		if (append_text(buffer, length, capacity,
				escape ? escape : cursor, escape ? 2U : 1U) < 0)
			return -1;
	}
	return append_text(buffer, length, capacity, "\"", 1);
}

static char *multi_quoted_text(const char *text)
{
	char *buffer = NULL;
	size_t length = 0, capacity = 0;
	const char *cursor = text ? text : "";

	if (!*cursor)
		return strdup("");
	for (;;) {
		const char *end = strchr(cursor, '\n');
		size_t count = end ? (size_t)(end - cursor) : strlen(cursor);
		char *part = strndup(cursor, count);

		if (!part || append_quoted(&buffer, &length, &capacity, part) < 0) {
			free(part);
			free(buffer);
			return NULL;
		}
		free(part);
		if (!end)
			break;
		if (append_text(&buffer, &length, &capacity, "\n", 1) < 0) {
			free(buffer);
			return NULL;
		}
		cursor = end + 1;
	}
	return buffer ? buffer : strdup("");
}

static int parse_hex(const char *text, uint8_t **out, size_t *out_length)
{
	uint8_t *data = NULL;
	size_t length = 0, capacity = 0;

	while (text && *text) {
		unsigned int value = 0;
		unsigned int digits = 0;
		uint8_t *next;

		while (*text == ' ' || *text == ',' || *text == '\\' ||
		       *text == '\t' || *text == '\r' || *text == '\n')
			text++;
		if (!*text)
			break;
		if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
			text += 2;
		while (digits < 2 && isxdigit((unsigned char)*text)) {
			value = (value << 4) | (isdigit((unsigned char)*text) ?
				*text - '0' : (tolower((unsigned char)*text) - 'a' + 10));
			text++;
			digits++;
		}
		if (!digits || (isxdigit((unsigned char)*text) && digits == 2))
			goto invalid;
		if (length == capacity) {
			capacity = capacity ? capacity * 2U : 128U;
			next = realloc(data, capacity);
			if (!next)
				goto fail;
			data = next;
		}
		data[length++] = (uint8_t)value;
	}
	*out = data;
	*out_length = length;
	return 0;
invalid:
	errno = EINVAL;
fail:
	free(data);
	return -1;
}

static int parse_uint_base(const char *text, uint64_t maximum, int base,
			   uint64_t *out)
{
	char *end;
	unsigned long long value;

	if (!text || !*text || *text == '-')
		return errno = EINVAL, -1;
	errno = 0;
	value = strtoull(text, &end, base);
	if (errno || end == text || *end || value > maximum)
		return errno = EINVAL, -1;
	*out = value;
	return 0;
}

static int parse_number_base(const char *text, int *base)
{
	if (!text || !*text || !strcmp(text, "auto")) {
		*base = 0;
		return 0;
	}
	if (!strcasecmp(text, "octal"))
		*base = 8;
	else if (!strcasecmp(text, "decimal"))
		*base = 10;
	else if (!strcasecmp(text, "hexadecimal") || !strcasecmp(text, "hex"))
		*base = 16;
	else
		return errno = EINVAL, -1;
	return 0;
}

static int value_text(hive_h *hive, hive_value_h value, hive_type type,
			      char **out)
{
	char *text = NULL;
	size_t length = 0;
	void *data;

	switch (type) {
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		text = hivex_value_string(hive, value);
		break;
	case hive_t_REG_MULTI_SZ:
		data = hivex_value_value(hive, value, NULL, &length);
		if (data) {
			text = multi_plain_text(data, length);
			free(data);
		}
		break;
	case hive_t_REG_DWORD:
	case hive_t_REG_DWORD_BIG_ENDIAN: {
		uint32_t number = (uint32_t)hivex_value_dword(hive, value);

		if (asprintf(&text, "%u", number) < 0)
			text = NULL;
		break;
	}
	case hive_t_REG_QWORD: {
		uint64_t number = (uint64_t)hivex_value_qword(hive, value);

		if (asprintf(&text, "%llu",
				(unsigned long long)number) < 0)
			text = NULL;
		break;
	}
	default:
		data = hivex_value_value(hive, value, NULL, &length);
		if (data) {
			text = hex_text(data, length);
			free(data);
		}
		break;
	}
	if (!text) {
		data = hivex_value_value(hive, value, NULL, &length);
		if (data) {
			text = hex_text(data, length);
			free(data);
		}
	}
	if (!text)
		return -1;
	*out = text;
	return 0;
}

static int set_value_text(regedit_hive *hive, const char *path,
				  const char *name, hive_type type,
				  const char *text, int base)
{
	uint8_t *data = NULL;
	size_t length = 0;
	uint64_t number;
	char *quoted;
	int result;

	text = text ? text : "";
	switch (type) {
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		return regedit_set_text(hive, path, name, type, text);
	case hive_t_REG_MULTI_SZ:
		quoted = multi_quoted_text(text);
		if (!quoted)
			return -1;
		result = regedit_set_text(hive, path, name, type, quoted);
		free(quoted);
		return result;
	case hive_t_REG_DWORD:
		if (parse_uint_base(text, UINT32_MAX, base, &number) < 0)
			return -1;
		number = htole32((uint32_t)number);
		return regedit_set_value(hive, path, name, type, &number, 4);
	case hive_t_REG_DWORD_BIG_ENDIAN:
		if (parse_uint_base(text, UINT32_MAX, base, &number) < 0)
			return -1;
		number = htobe32((uint32_t)number);
		return regedit_set_value(hive, path, name, type, &number, 4);
	case hive_t_REG_QWORD:
		if (parse_uint_base(text, UINT64_MAX, base, &number) < 0)
			return -1;
		number = htole64(number);
		return regedit_set_value(hive, path, name, type, &number, 8);
	default:
		if (parse_hex(text, &data, &length) < 0)
			return -1;
		result = regedit_set_value(hive, path, name, type, data, length);
		free(data);
		return result;
	}
}

static int add_value_map(ipcbus_value *array, hive_h *hive, hive_value_h value)
{
	ipcbus_value *item = NULL;
	char *name = NULL, *text = NULL, *data = NULL;
	hive_type type;
	size_t length = 0;
	int result = -1;

	name = hivex_value_key(hive, value);
	if (!name ||
	    hivex_value_type(hive, value, &type, &length) < 0 ||
	    value_text(hive, value, type, &text) < 0)
		goto done;
	data = hivex_value_value(hive, value, NULL, &length);
	if (!data)
		goto done;
	item = ipcbus_value_map();
	if (!item)
		goto done;
	if (map_set_string(item, "name", name) < 0 ||
	    map_set_string(item, "type", regedit_type_name(type)) < 0 ||
	    map_set_int(item, "length", (int64_t)length) < 0 ||
	    map_set_string(item, "text", text) < 0 ||
	    map_set_blob(item, "data", data, length) < 0 ||
	    ipcbus_value_append(array, item) < 0) {
		ipcbus_value_free(item);
		item = NULL;
		goto done;
	}
	item = NULL;
	result = 0;
done:
	ipcbus_value_free(item);
	free(name);
	free(text);
	free(data);
	return result;
}

static int reg_list_key(struct script *script, script_value *args,
				size_t count, script_value *result)
{
	const char *path, *key;
	regedit_hive hive = {0};
	hive_node_h node;
	hive_node_h *children = NULL;
	hive_value_h *values = NULL;
	ipcbus_value *map = NULL, *keys = NULL, *items = NULL;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	key = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !*path || !key)
		return errno = EINVAL, -1;
	if (regedit_open(&hive, path, true) < 0)
		return -1;
	node = regedit_node(&hive, key, false);
	if (!node)
		goto fail;
	map = ipcbus_value_map();
	keys = ipcbus_value_array();
	items = ipcbus_value_array();
	if (!map || !keys || !items)
		goto fail;
	children = hivex_node_children(hive.hive, node);
	for (size_t i = 0; children && children[i]; i++) {
		char *name = hivex_node_name(hive.hive, children[i]);
		ipcbus_value *item = NULL;

		if (!name)
			goto fail;
		item = ipcbus_value_string(name);
		if (!item || ipcbus_value_append(keys, item) < 0) {
			ipcbus_value_free(item);
			free(name);
			goto fail;
		}
		free(name);
	}
	values = hivex_node_values(hive.hive, node);
	for (size_t i = 0; values && values[i]; i++)
		if (add_value_map(items, hive.hive, values[i]) < 0)
			goto fail;
	if (map_set_string(map, "key", key) < 0 ||
	    ipcbus_value_set(map, "subkeys", keys) < 0 ||
	    ipcbus_value_set(map, "values", items) < 0 ||
	    map_set_bool(map, "writable", !hive.recovery) < 0 ||
	    map_set_bool(map, "recovery", hive.recovery) < 0 ||
	    map_set_bool(map, "logs", hive.logs) < 0)
		goto fail;
	keys = NULL;
	items = NULL;
	result->value = map;
	free(children);
	free(values);
	regedit_close(&hive);
	return 0;
fail:
	free(children);
	free(values);
	ipcbus_value_free(keys);
	ipcbus_value_free(items);
	ipcbus_value_free(map);
	regedit_close(&hive);
	return -1;
}

static int reg_value_get(struct script *script, script_value *args,
				size_t count, script_value *result)
{
	const char *path, *key, *name;
	regedit_hive hive = {0};
	hive_node_h node;
	hive_value_h value;
	ipcbus_value *map = NULL;
	char *text = NULL, *data = NULL;
	hive_type type;
	size_t length = 0;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	key = ipcbus_value_as_string(args[1].value, NULL);
	name = ipcbus_value_as_string(args[2].value, NULL);
	if (!path || !*path || !key || !name)
		return errno = EINVAL, -1;
	if (regedit_open(&hive, path, true) < 0)
		goto fail;
	node = regedit_node(&hive, key, false);
	if (!node)
		goto fail;
	value = hivex_node_get_value(hive.hive, node, name);
	if (!value)
		goto fail;
	if (hivex_value_type(hive.hive, value, &type, &length) < 0 ||
	    value_text(hive.hive, value, type, &text) < 0)
		goto fail;
	data = hivex_value_value(hive.hive, value, NULL, &length);
	if (!data)
		goto fail;
	map = ipcbus_value_map();
	if (!map)
		goto fail;
	if (map_set_string(map, "name", name) < 0 ||
	    map_set_string(map, "type", regedit_type_name(type)) < 0 ||
	    map_set_string(map, "text", text) < 0 ||
	    map_set_int(map, "length", (int64_t)length) < 0 ||
	    map_set_blob(map, "data", data, length) < 0)
		goto fail;
	result->value = map;
	free(text);
	free(data);
	regedit_close(&hive);
	return 0;
fail:
	free(text);
	free(data);
	ipcbus_value_free(map);
	regedit_close(&hive);
	return -1;
}

static int contains_ci(const char *text, const char *needle)
{
	size_t length;

	if (!needle || !*needle)
		return 1;
	length = strlen(needle);
	for (; *text; text++) {
		size_t i;

		for (i = 0; i < length && text[i]; i++)
			if (tolower((unsigned char)text[i]) !=
			    tolower((unsigned char)needle[i]))
				break;
		if (i == length)
			return 1;
	}
	return 0;
}

struct search_state {
	const char *needle;
	ipcbus_value *matches;
	hive_node_h *ancestors;
};

static int search_add(struct search_state *state, const char *kind,
			      const char *path, const char *name,
			      const char *type, const char *text)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item || map_set_string(item, "kind", kind) < 0 ||
	    map_set_string(item, "path", path) < 0 ||
	    map_set_string(item, "name", name) < 0 ||
	    (type && map_set_string(item, "type", type) < 0) ||
	    (text && map_set_string(item, "text", text) < 0) ||
	    ipcbus_value_append(state->matches, item) < 0) {
		ipcbus_value_free(item);
		return -1;
	}
	return 0;
}

static int search_node(struct search_state *state, hive_h *hive,
				       hive_node_h node, const char *path,
				       unsigned int depth)
{
	hive_node_h *children;
	hive_value_h *values;

	if (depth >= REG_MAX_DEPTH)
		return errno = ELOOP, -1;
	for (unsigned int i = 0; i < depth; i++)
		if (state->ancestors[i] == node)
			return errno = ELOOP, -1;
	state->ancestors[depth] = node;
	if (contains_ci(path, state->needle) &&
	    search_add(state, "key", path, path, NULL, NULL) < 0)
		return -1;
	values = hivex_node_values(hive, node);
	for (size_t i = 0; values && values[i]; i++) {
		char *name = hivex_value_key(hive, values[i]);
		char *text = NULL;
		hive_type type;
		size_t length;

		if (!name || hivex_value_type(hive, values[i], &type, &length) < 0 ||
		    value_text(hive, values[i], type, &text) < 0) {
			free(name);
			free(values);
			return -1;
		}
		if ((contains_ci(name, state->needle) || contains_ci(text, state->needle)) &&
		    search_add(state, "value", path, name,
				regedit_type_name(type), text) < 0) {
			free(name);
			free(text);
			free(values);
			return -1;
		}
		free(name);
		free(text);
	}
	free(values);
	children = hivex_node_children(hive, node);
	for (size_t i = 0; children && children[i]; i++) {
		char *name = hivex_node_name(hive, children[i]);
		char *child_path;
		int result;

		if (!name || (path[0] ? asprintf(&child_path, "%s\\%s", path, name) :
				      asprintf(&child_path, "%s", name)) < 0) {
			free(name);
			free(children);
			return -1;
		}
		result = search_node(state, hive, children[i], child_path, depth + 1);
		free(name);
		free(child_path);
		if (result < 0) {
			free(children);
			return -1;
		}
	}
	free(children);
	return 0;
}

static int reg_search(struct script *script, script_value *args,
			      size_t count, script_value *result)
{
	const char *path, *needle;
	regedit_hive hive = {0};
	ipcbus_value *matches;
	hive_node_h *ancestors = NULL;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	needle = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !*path || !needle)
		return errno = EINVAL, -1;
	if (regedit_open(&hive, path, true) < 0)
		return -1;
	matches = ipcbus_value_array();
	if (!matches)
		goto fail;
	ancestors = calloc(REG_MAX_DEPTH, sizeof(*ancestors));
	if (!ancestors)
		goto fail;
	{
		struct search_state state = {
			.needle = needle,
			.matches = matches, .ancestors = ancestors,
		};
		if (search_node(&state, hive.hive, hivex_root(hive.hive), "", 0) < 0)
			goto fail;
	}
	result->value = matches;
	free(ancestors);
	regedit_close(&hive);
	return 0;
fail:
	free(ancestors);
	ipcbus_value_free(matches);
	regedit_close(&hive);
	return -1;
}

static int clone_node(regedit_hive *hive, hive_node_h source,
			      hive_node_h destination, hive_node_h *ancestors,
				      unsigned int depth)
{
	hive_value_h *values;
	hive_node_h *children;

	if (depth >= REG_MAX_DEPTH)
		return errno = ELOOP, -1;
	for (unsigned int i = 0; i < depth; i++)
		if (ancestors[i] == source)
			return errno = ELOOP, -1;
	ancestors[depth] = source;
	values = hivex_node_values(hive->hive, source);
	for (size_t i = 0; values && values[i]; i++) {
		char *name = hivex_value_key(hive->hive, values[i]);
		char *data;
		hive_type type;
		size_t length;
		hive_set_value value;

		data = name ? hivex_value_value(hive->hive, values[i], &type, &length) : NULL;
		if (!name || !data || length > REG_MAX_VALUE) {
			free(name);
			free(data);
			free(values);
			return errno = EINVAL, -1;
		}
		value.key = name;
		value.t = type;
		value.len = length;
		value.value = data;
		if (hivex_node_set_value(hive->hive, destination, &value, 0) < 0) {
			free(name);
			free(data);
			free(values);
			return -1;
		}
		free(name);
		free(data);
	}
	free(values);
	children = hivex_node_children(hive->hive, source);
	for (size_t i = 0; children && children[i]; i++) {
		char *name = hivex_node_name(hive->hive, children[i]);
		hive_node_h child;
		int result;

		if (!name) {
			free(children);
			return -1;
		}
		child = hivex_node_add_child(hive->hive, destination, name);
		if (!child) {
			free(name);
			free(children);
			return -1;
		}
		result = clone_node(hive, children[i], child, ancestors, depth + 1);
		free(name);
		if (result < 0) {
			free(children);
			return -1;
		}
	}
	free(children);
	return 0;
}

static int reg_rename_key(regedit_hive *hive, const char *old_path,
				  const char *new_path)
{
	hive_node_h source, destination, parent;
	char *normalized = NULL, *slash, *parent_path = NULL, *name;
	hive_node_h *ancestors = NULL;
	const char *old = old_path;
	size_t old_length;

	while (old && *old == '\\')
		old++;
	old_length = old ? strlen(old) : 0;
	while (old_length && old[old_length - 1] == '\\')
		old_length--;
	if (new_path && old_length &&
	    !strncasecmp(new_path, old, old_length) &&
	    new_path[old_length] == '\\')
		return errno = EINVAL, -1;
	source = regedit_node(hive, old_path, false);
	if (!source)
		return -1;
	if (regedit_node(hive, new_path, false))
		return errno = EEXIST, -1;
	normalized = strdup(new_path ? new_path : "");
	if (!normalized)
		return -1;
	while (*normalized == '\\')
		memmove(normalized, normalized + 1, strlen(normalized));
	while ((slash = strrchr(normalized, '\\')) && slash[1] == 0)
		*slash = 0;
	slash = strrchr(normalized, '\\');
	if (slash) {
		*slash = 0;
		parent_path = strdup(normalized);
		name = strdup(slash + 1);
	} else {
		parent_path = strdup("");
		name = strdup(normalized);
	}
	free(normalized);
	if (!parent_path || !name || !*name || strchr(name, '\\'))
		goto invalid;
	ancestors = calloc(REG_MAX_DEPTH, sizeof(*ancestors));
	if (!ancestors)
		goto fail;
	parent = regedit_node(hive, parent_path, false);
	if (!parent)
		goto fail;
	destination = hivex_node_add_child(hive->hive, parent, name);
	if (!destination)
		goto fail;
	if (clone_node(hive, source, destination, ancestors, 0) < 0 ||
	    regedit_delete_key(hive, old_path) < 0)
		goto fail;
	free(parent_path);
	free(name);
	free(ancestors);
	return 0;
invalid:
	errno = EINVAL;
fail:
	free(parent_path);
	free(name);
	free(ancestors);
	return -1;
}

static int reg_apply(struct script *script, script_value *args,
			     size_t count, script_value *result)
{
	const char *path, *operation;
	const ipcbus_value *options;
	regedit_hive hive = {0};
	const char *key, *name, *type_name, *text;
	hive_type type;
	int base = 0;
	int rc = -1;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	operation = ipcbus_value_as_string(args[1].value, NULL);
	options = args[2].value;
	if (!path || !*path || !operation ||
	    !options || ipcbus_value_type(options) != IPCBUS_TYPE_MAP)
		return errno = EINVAL, -1;
	if (!strcmp(operation, "export")) {
		const char *file = map_string(options, "file");
		const char *prefix = map_string(options, "prefix");

		key = map_string(options, "key");
		if (!file || !key)
			return errno = EINVAL, -1;
		if (regedit_open(&hive, path, true) < 0)
			return -1;
		if (prefix && regedit_set_prefix(&hive, prefix) < 0)
			goto done;
		rc = regedit_export(&hive, key, file);
		goto done;
	}
	if (!strcmp(operation, "import")) {
		const char *file = map_string(options, "file");
		const char *prefix = map_string(options, "prefix");

		key = map_string(options, "key");
		if (!file || !key)
			return errno = EINVAL, -1;
		if (regedit_open(&hive, path, false) < 0)
			return -1;
		if (hive.recovery) {
			errno = EROFS;
			goto done;
		}
		if (prefix && regedit_set_prefix(&hive, prefix) < 0)
			goto done;
		if (regedit_import(&hive, file, key) < 0)
			goto done;
		rc = regedit_commit(&hive);
		goto done;
	}
	if (regedit_open(&hive, path, false) < 0)
		return -1;
	if (hive.recovery) {
		errno = EROFS;
		goto done;
	}
	key = map_string(options, "key");
	if (!strcmp(operation, "mkdir")) {
		if (!key)
			goto invalid;
		rc = regedit_mkdir(&hive, key);
	} else if (!strcmp(operation, "delete-key")) {
		if (!key)
			goto invalid;
		rc = regedit_delete_key(&hive, key);
	} else if (!strcmp(operation, "delete-value")) {
		name = map_string(options, "name");
		if (!key || !name)
			goto invalid;
		rc = regedit_delete_value(&hive, key, name);
	} else if (!strcmp(operation, "set-value")) {
		name = map_string(options, "name");
		type_name = map_string(options, "type");
		text = map_string(options, "text");
		if (!key || !name || !type_name || !text ||
		    regedit_type_parse(type_name, &type) < 0 ||
		    parse_number_base(map_string(options, "base"), &base) < 0)
			goto invalid;
		rc = set_value_text(&hive, key, name, type, text, base);
	} else if (!strcmp(operation, "rename-value")) {
		const char *new_name = map_string(options, "new_name");
		regedit_data data = {0};

		name = map_string(options, "name");
		if (!key || !name || !new_name)
			goto invalid;
		if (regedit_get_value(&hive, key, name, &data) < 0)
			goto done;
		rc = regedit_set_value(&hive, key, new_name, data.type,
					data.data, data.length);
		if (rc == 0)
			rc = regedit_delete_value(&hive, key, name);
		regedit_data_free(&data);
	} else if (!strcmp(operation, "rename-key")) {
		const char *new_path = map_string(options, "new_path");

		if (!key || !new_path || !*new_path)
			goto invalid;
		rc = reg_rename_key(&hive, key, new_path);
	} else {
		errno = EINVAL;
		goto done;
	}
	if (rc == 0)
		rc = regedit_commit(&hive);
	goto done;
invalid:
	errno = EINVAL;
done:
	regedit_close(&hive);
	if (rc < 0)
		return -1;
	result->value = ipcbus_value_bool(true);
	return result->value ? 0 : -1;
}

static int reg_permissions(struct script *script, script_value *args,
				   size_t count, script_value *result)
{
	const char *path;
	struct stat status;
	ipcbus_value *map;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !*path || stat(path, &status) < 0)
		return -1;
	map = ipcbus_value_map();
	if (!map || map_set_bool(map, "readable", access(path, R_OK) == 0) < 0 ||
	    map_set_bool(map, "writable", access(path, W_OK) == 0) < 0 ||
	    map_set_int(map, "mode", status.st_mode & 07777) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static const script_api registry_apis[] = {
	{"reg.list", "ss", 'v', reg_list_key},
	{"reg.value", "sss", 'v', reg_value_get},
	{"reg.search", "ss", 'v', reg_search},
	{"reg.apply", "ssv", 'v', reg_apply},
	{"reg.permissions", "s", 'v', reg_permissions},
};

const script_api *registry_editor_model_apis(size_t *count)
{
	if (count)
		*count = sizeof(registry_apis) / sizeof(*registry_apis);
	return registry_apis;
}
