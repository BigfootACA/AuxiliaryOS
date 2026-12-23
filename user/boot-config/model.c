// SPDX-License-Identifier: LGPL-3.0-or-later

#include "model.h"
#include <bcdedit.h>
#include <errno.h>
#include <ipcbus.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *map_string(const ipcbus_value *map, const char *name)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value ? ipcbus_value_as_string(value, NULL) : NULL;
}

static bool map_has(const ipcbus_value *map, const char *name)
{
	return ipcbus_value_get(map, name) != NULL;
}

static int map_int(const ipcbus_value *map, const char *name, int64_t *out)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value && ipcbus_value_as_int(value, out) ? 0 : -1;
}

static int map_bool(const ipcbus_value *map, const char *name, bool *out)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value && ipcbus_value_as_bool(value, out) ? 0 : -1;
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

static int parse_uint(const char *text, uint64_t maximum, uint64_t *out)
{
	char *end;
	unsigned long long value;

	if (!text || !*text || *text == '-')
		return errno = EINVAL, -1;
	errno = 0;
	value = strtoull(text, &end, 0);
	if (errno || end == text || *end || value > maximum)
		return errno = EINVAL, -1;
	*out = value;
	return 0;
}

static int add_object_summary(ipcbus_value *array, bcd_object *object)
{
	ipcbus_value *item = NULL;
	char *description = NULL;
	int result = -1;

	item = ipcbus_value_map();
	if (!item)
		return -1;
	description = bcd_object_description(object);
	if (map_set_string(item, "key", bcd_object_key(object)) < 0 ||
	    map_set_int(item, "type", bcd_object_type(object)) < 0 ||
	    map_set_string(item, "type_name", bcd_object_type_name(object)) < 0 ||
	    map_set_string(item, "description", description) < 0 ||
	    map_set_bool(item, "application", bcd_object_is_app_item(object)) < 0 ||
	    ipcbus_value_append(array, item) < 0)
		goto done;
	item = NULL;
	result = 0;
done:
	ipcbus_value_free(item);
	free(description);
	return result;
}

static int add_key_array(ipcbus_value *array, bcd_object **objects)
{
	for (size_t i = 0; objects && objects[i]; i++) {
		ipcbus_value *item = ipcbus_value_string(bcd_object_key(objects[i]));

		if (!item || ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			return -1;
		}
	}
	return 0;
}

static int add_boot_info(ipcbus_value *map, bcd_store *store)
{
	bcd_boot_info info = {0};
	ipcbus_value *item = NULL;
	char guid[40];
	char *text = NULL;
	int result = -1;

	if (bcd_store_read_boot_info(store, &info) < 0)
		return 0;
	item = ipcbus_value_map();
	if (!item)
		goto done;
	guid[0] = 0;
	if (info.has_default_object)
		bcd_guid_format(&info.default_object, guid, sizeof(guid));
	if (map_set_string(item, "description", info.description) < 0 ||
	    map_set_string(item, "locale", info.locale) < 0 ||
	    map_set_int(item, "timeout", info.has_timeout ? info.timeout : 0) < 0 ||
	    map_set_bool(item, "display_boot_menu", info.display_boot_menu) < 0 ||
	    map_set_bool(item, "disable_integrity_checks", info.disable_integrity_checks) < 0 ||
	    map_set_bool(item, "no_error_display", info.no_error_display) < 0 ||
	    map_set_bool(item, "attempt_resume", info.attempt_resume) < 0 ||
	    map_set_bool(item, "process_custom_actions_first",
		info.process_custom_actions_first) < 0 ||
	    map_set_bool(item, "persist_boot_sequence", info.persist_boot_sequence) < 0 ||
	    map_set_bool(item, "display_advanced_options", info.display_advanced_options) < 0 ||
	    map_set_bool(item, "display_options_edit", info.display_options_edit) < 0 ||
	    map_set_string(item, "default_object", guid) < 0)
		goto done;
	guid[0] = 0;
	if (info.has_resume_object)
		bcd_guid_format(&info.resume_object, guid, sizeof(guid));
	if (map_set_string(item, "resume_object", guid) < 0)
		goto done;
	text = bcd_guid_list_text(info.display_order, info.display_order_count);
	if (map_set_string(item, "display_order", text) < 0)
		goto done;
	free(text);
	text = bcd_guid_list_text(info.boot_sequence, info.boot_sequence_count);
	if (map_set_string(item, "boot_sequence", text) < 0)
		goto done;
	free(text);
	text = bcd_guid_list_text(info.tools_display_order,
		info.tools_display_order_count);
	if (map_set_string(item, "tools_display_order", text) < 0)
		goto done;
	if (ipcbus_value_set(map, "info", item) < 0)
		goto done;
	item = NULL;
	result = 0;
done:
	free(text);
	ipcbus_value_free(item);
	bcd_boot_info_clear(&info);
	return result;
}

static int bcd_list_objects(struct script *script, script_value *args,
				    size_t count, script_value *result)
{
	const char *path;
	bcd_store *store = NULL;
	bcd_object **objects = NULL, **order = NULL;
	ipcbus_value *map = NULL, *items = NULL, *order_items = NULL;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !*path)
		return errno = EINVAL, -1;
	store = bcd_store_open(path, false);
	if (!store)
		return -1;
	map = ipcbus_value_map();
	items = ipcbus_value_array();
	order_items = ipcbus_value_array();
	if (!map || !items || !order_items)
		goto fail;
	objects = bcd_store_objects(store);
	for (size_t i = 0; objects && objects[i]; i++)
		if (add_object_summary(items, objects[i]) < 0)
			goto fail;
	order = bcd_store_display_order(store);
	if (order) {
		if (add_key_array(order_items, order) < 0)
			goto fail;
	} else {
		for (size_t i = 0; objects && objects[i]; i++)
			if (bcd_object_type(objects[i]) == 0x10200003) {
				ipcbus_value *item = ipcbus_value_string(
					bcd_object_key(objects[i]));

				if (!item || ipcbus_value_append(order_items, item) < 0) {
					ipcbus_value_free(item);
					goto fail;
				}
			}
	}
	if (map_set_string(map, "path", path) < 0 ||
	    ipcbus_value_set(map, "objects", items) < 0 ||
	    ipcbus_value_set(map, "order", order_items) < 0 ||
	    add_boot_info(map, store) < 0)
		goto fail;
	items = NULL;
	order_items = NULL;
	result->value = map;
	free(objects);
	free(order);
	bcd_store_close(store);
	return 0;
fail:
	ipcbus_value_free(map);
	ipcbus_value_free(items);
	ipcbus_value_free(order_items);
	free(objects);
	free(order);
	bcd_store_close(store);
	return -1;
}

static int element_value(bcd_element *element, ipcbus_value *item)
{
	bcd_format format = bcd_element_format(element);
	char *text = NULL;
	void *data = NULL;
	size_t length = 0;
	int result = -1;

	if (format == BCD_FORMAT_STRING)
		text = bcd_element_string(element);
	else if (format == BCD_FORMAT_OBJECT || format == BCD_FORMAT_OBJECT_LIST)
		text = format == BCD_FORMAT_OBJECT ? bcd_element_string(element) :
			bcd_element_guid_list_text(element);
	else if (format == BCD_FORMAT_DEVICE) {
		bcd_device *device = bcd_element_device(element);

		text = device ? bcd_device_text(device) : NULL;
		bcd_device_free(device);
	} else if (format == BCD_FORMAT_INTEGER) {
		text = malloc(32);
		if (text)
			snprintf(text, 32, "%llu",
				(unsigned long long)bcd_element_number(element, 0));
	} else if (format == BCD_FORMAT_BOOLEAN) {
		bool value;

		data = bcd_element_data(element, &length);
		value = data && length && *(const uint8_t *)data;
		free(data);
		data = NULL;
		text = strdup(value ? "true" : "false");
	}
	if (text) {
		if (map_set_string(item, "text", text) < 0)
			goto done;
		result = 0;
		goto done;
	}
	data = bcd_element_data(element, &length);
	if (!data && length)
		goto done;
	if (map_set_blob(item, "data", data, length) < 0)
		goto done;
	result = 0;
done:
	free(text);
	free(data);
	return result;
}

static int bcd_object_detail(struct script *script, script_value *args,
				     size_t count, script_value *result)
{
	const char *path, *identifier;
	bcd_store *store = NULL;
	bcd_object *object;
	bcd_element **elements = NULL;
	ipcbus_value *map = NULL, *array = NULL;
	char *description = NULL;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	identifier = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !*path || !identifier)
		return errno = EINVAL, -1;
	store = bcd_store_open(path, false);
	if (!store)
		goto fail;
	object = bcd_store_object(store, identifier);
	if (!object)
		goto fail;
	map = ipcbus_value_map();
	array = ipcbus_value_array();
	if (!map || !array)
		goto fail;
	description = bcd_object_description(object);
	elements = bcd_object_elements(object);
	if (map_set_string(map, "key", bcd_object_key(object)) < 0 ||
	    map_set_int(map, "type", bcd_object_type(object)) < 0 ||
	    map_set_string(map, "type_name", bcd_object_type_name(object)) < 0 ||
	    map_set_string(map, "description", description) < 0)
		goto fail;
	for (size_t i = 0; elements && elements[i]; i++) {
		ipcbus_value *item = ipcbus_value_map();

		if (!item || map_set_string(item, "key", bcd_element_key(elements[i])) < 0 ||
		    map_set_string(item, "name", bcd_element_name(elements[i])) < 0 ||
		    map_set_int(item, "type", bcd_element_type(elements[i])) < 0 ||
		    map_set_int(item, "format", bcd_element_format(elements[i])) < 0 ||
		    element_value(elements[i], item) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	if (ipcbus_value_set(map, "elements", array) < 0)
		goto fail;
	array = NULL;
	result->value = map;
	free(description);
	free(elements);
	bcd_store_close(store);
	return 0;
fail:
	free(description);
	free(elements);
	ipcbus_value_free(array);
	ipcbus_value_free(map);
	bcd_store_close(store);
	return -1;
}

static int object_from_options(bcd_store *store, const ipcbus_value *options,
				       bcd_object **out)
{
	const char *identifier = map_string(options, "id");

	if (!identifier)
		return errno = ENOENT, -1;
	*out = bcd_store_object(store, identifier);
	if (!*out)
		return errno = ENOENT, -1;
	return 0;
}

static int append_order_object(bcd_store *store, bcd_object *object)
{
	bcd_object **order = bcd_store_display_order(store);
	bcd_object **objects;
	size_t count = 0;
	int result;

	if (order) {
		while (order[count])
			count++;
	} else {
		free(order);
		order = NULL;
		objects = bcd_store_objects(store);
		for (size_t i = 0; objects && objects[i]; i++)
			if (bcd_object_type(objects[i]) == 0x10200003)
				count++;
		if (count) {
			order = calloc(count + 1, sizeof(*order));
			if (!order) {
				free(objects);
				return -1;
			}
			count = 0;
			for (size_t i = 0; objects[i]; i++)
				if (bcd_object_type(objects[i]) == 0x10200003)
					order[count++] = objects[i];
		}
		free(objects);
	}
	if (!order) {
		order = calloc(2, sizeof(*order));
		if (!order)
			return -1;
	} else {
		bcd_object **next = realloc(order, (count + 2) * sizeof(*next));

		if (!next) {
			free(order);
			return -1;
		}
		order = next;
	}
	order[count++] = object;
	order[count] = NULL;
	result = bcd_store_set_display_order(store, order, count);
	free(order);
	return result;
}

static int set_object_locale(bcd_object *object, const char *locale)
{
	bcd_element *element;

	if (locale && *locale) {
		if (bcd_locale_validate(locale, strlen(locale)) < 0)
			return -1;
		return bcd_object_set_string(object, 0x12000005, locale);
	}
	element = bcd_object_element_by_type(object, 0x12000005);
	return element ? bcd_object_delete_element(object, element) : 0;
}

static int set_object_number(bcd_object *object, uint32_t type,
				     const char *text)
{
	bcd_element *element;
	uint64_t value;

	if (parse_uint(text, UINT64_MAX, &value) < 0)
		return -1;
	element = bcd_object_element_by_type(object, type);
	if (!element)
		element = bcd_object_create_element(object, type);
	if (!element)
		return -1;
	return bcd_element_set_number(element, value);
}

static int apply_app_item(bcd_store *store, const ipcbus_value *options)
{
	bcd_object *object;
	const char *value;
	int64_t number;
	bool checked;
	uint32_t type;

	if (object_from_options(store, options, &object) < 0)
		return -1;
	value = map_string(options, "description");
	if (value && bcd_object_set_description(object, value) < 0)
		return -1;
	if (map_has(options, "locale") &&
	    set_object_locale(object, map_string(options, "locale")) < 0)
		return -1;
	value = map_string(options, "inherited");
	if (value && bcd_object_set_guid_list_text(object, 0x14000006, value) < 0)
		return -1;
	type = bcd_object_type(object);
	if ((type == 0x10200003 || type == 0x20200003 || type == 0x1020000a)) {
		value = map_string(options, "path");
		if (value && *value && bcd_object_set_string(object, 0x12000002, value) < 0)
			return -1;
		value = map_string(options, "root");
		if (value && *value && bcd_object_set_string(object, 0x22000002, value) < 0)
			return -1;
	}
	if ((type == 0x10200005 || type == 0x20200005)) {
		value = map_string(options, "pass_count");
		if (value && set_object_number(object, 0x25000001, value) < 0)
			return -1;
		value = map_string(options, "failure_count");
		if (value && set_object_number(object, 0x25000003, value) < 0)
			return -1;
	}
	if (type == 0x10200004 || type == 0x20200004) {
		if (map_has(options, "resume_custom") &&
		    (map_bool(options, "resume_custom", &checked) < 0 ||
		     bcd_object_set_boolean(object, 0x26000003, checked) < 0))
			return -1;
		if (map_has(options, "resume_debug") &&
		    (map_bool(options, "resume_debug", &checked) < 0 ||
		     bcd_object_set_boolean(object, 0x26000006, checked) < 0))
			return -1;
	}
	(void)number;
	return 0;
}

static int parse_reference(bcd_store *store, const char *text,
				   bool *present, bcd_guid *guid)
{
	bcd_object *object;

	if (!text || !*text) {
		*present = false;
		return 0;
	}
	object = bcd_store_object(store, text);
	if (!object)
		return -1;
	*present = true;
	*guid = *bcd_object_guid(object);
	return 0;
}

static int parse_guid_list(const ipcbus_value *options, const char *name,
				   bcd_guid **out, size_t *count)
{
	const char *text = map_string(options, name);

	if (!text)
		return 0;
	return bcd_guid_list_parse(text, out, count);
}

static int set_info_bool(const ipcbus_value *options, const char *name,
				 bool *field)
{
	bool value;

	if (!map_has(options, name))
		return 0;
	if (map_bool(options, name, &value) < 0)
		return -1;
	*field = value;
	return 0;
}

static int apply_boot_info(bcd_store *store, const ipcbus_value *options)
{
	bcd_boot_info info = {0};
	bcd_guid *display = NULL, *sequence = NULL, *tools = NULL;
	const char *text;
	int64_t number;
	int result = -1;

	if (bcd_store_read_boot_info(store, &info) < 0)
		return -1;
	if (map_has(options, "description")) {
		text = map_string(options, "description");
		free(info.description);
		info.description = strdup(text ? text : "");
		if (!info.description)
			goto done;
	}
	if (map_has(options, "locale")) {
		text = map_string(options, "locale");
		if (text && *text && bcd_locale_validate(text, strlen(text)) < 0)
			goto done;
		free(info.locale);
		info.locale = text && *text ? strdup(text) : NULL;
		if (text && *text && !info.locale)
			goto done;
	}
	if (map_has(options, "timeout")) {
		if (map_int(options, "timeout", &number) < 0 || number < 0 ||
		    number > UINT32_MAX)
			goto done;
		info.has_timeout = true;
		info.timeout = (uint32_t)number;
	}
	if (set_info_bool(options, "display_boot_menu", &info.display_boot_menu) < 0 ||
	    set_info_bool(options, "no_error_display", &info.no_error_display) < 0 ||
	    set_info_bool(options, "attempt_resume", &info.attempt_resume) < 0 ||
	    set_info_bool(options, "process_custom_actions_first",
		&info.process_custom_actions_first) < 0 ||
	    set_info_bool(options, "persist_boot_sequence",
		&info.persist_boot_sequence) < 0 ||
	    set_info_bool(options, "disable_integrity_checks",
		&info.disable_integrity_checks) < 0 ||
	    set_info_bool(options, "display_advanced_options",
		&info.display_advanced_options) < 0 ||
	    set_info_bool(options, "display_options_edit",
		&info.display_options_edit) < 0)
		goto done;
	if (map_has(options, "default_object") && parse_reference(store,
		map_string(options, "default_object"), &info.has_default_object,
		&info.default_object) < 0)
		goto done;
	if (map_has(options, "resume_object") && parse_reference(store,
		map_string(options, "resume_object"), &info.has_resume_object,
		&info.resume_object) < 0)
		goto done;
	if (parse_guid_list(options, "display_order", &display,
		&info.display_order_count) < 0 ||
	    parse_guid_list(options, "boot_sequence", &sequence,
		&info.boot_sequence_count) < 0 ||
	    parse_guid_list(options, "tools_display_order", &tools,
		&info.tools_display_order_count) < 0)
		goto done;
	if (map_has(options, "display_order")) {
		info.has_display_order = true;
		bcd_guid_list_free(info.display_order);
		info.display_order = display;
		display = NULL;
	}
	if (map_has(options, "boot_sequence")) {
		info.has_boot_sequence = true;
		bcd_guid_list_free(info.boot_sequence);
		info.boot_sequence = sequence;
		sequence = NULL;
	}
	if (map_has(options, "tools_display_order")) {
		info.has_tools_display_order = true;
		bcd_guid_list_free(info.tools_display_order);
		info.tools_display_order = tools;
		tools = NULL;
	}
	if (bcd_boot_info_validate(store, &info) < 0 ||
	    bcd_store_write_boot_info(store, &info) < 0)
		goto done;
	result = bcd_store_commit(store);
done:
	bcd_guid_list_free(display);
	bcd_guid_list_free(sequence);
	bcd_guid_list_free(tools);
	bcd_boot_info_clear(&info);
	return result;
}

static int apply_boot_data(bcd_store *store, const ipcbus_value *options)
{
	bcd_object *object;
	bcd_element *element;
	const char *element_name, *text;
	uint32_t type;
	bcd_device device;

	if (object_from_options(store, options, &object) < 0)
		return -1;
	element_name = map_string(options, "element");
	type = element_name && !strcasecmp(element_name, "os") ?
		0x21000001 : 0x11000001;
	element = bcd_object_element_by_type(object, type);
	text = map_string(options, "text");
	if (!text || !*text) {
		if (!element)
			return 0;
		return bcd_object_delete_element(object, element);
	}
	if (bcd_device_parse_text(text, &device) < 0)
		return -1;
	if (!element)
		element = bcd_object_create_element(object, type);
	if (!element) {
		bcd_device_clear(&device);
		return -1;
	}
	if (bcd_element_set_device(element, &device) < 0) {
		bcd_device_clear(&device);
		return -1;
	}
	bcd_device_clear(&device);
	return 0;
}

static int apply_element(bcd_store *store, const ipcbus_value *options,
				 bool remove)
{
	bcd_object *object;
	bcd_element *element;
	const char *type_text, *format, *text;
	uint32_t type;
	uint64_t number = 0;
	bool boolean;
	uint8_t *data = NULL;
	size_t length = 0;
	bool named;

	if (object_from_options(store, options, &object) < 0)
		return -1;
	type_text = map_string(options, "type");
	if (!type_text || !*type_text)
		return errno = EINVAL, -1;
	named = bcd_object_element_type_parse(object, type_text, &type);
	if (!named && parse_uint(type_text, UINT32_MAX, &number) < 0)
		return errno = EINVAL, -1;
	if (!named)
		type = (uint32_t)number;
	element = bcd_object_element_by_type(object, type);
	if (remove)
		return element ? bcd_object_delete_element(object, element) : 0;
	if (!element)
		element = bcd_object_create_element(object, type);
	if (!element)
		return -1;
	format = map_string(options, "format");
	text = map_string(options, "text");
	if (!format || !text)
		return errno = EINVAL, -1;
	if (!strcasecmp(format, "string"))
		return bcd_element_set_string(element, text);
	if (!strcasecmp(format, "integer")) {
		if (parse_uint(text, UINT64_MAX, &number) < 0)
			return -1;
		return bcd_element_set_number(element, number);
	}
	if (!strcasecmp(format, "boolean")) {
		if (!strcasecmp(text, "true"))
			boolean = true;
		else if (!strcasecmp(text, "false"))
			boolean = false;
		else
			return errno = EINVAL, -1;
		return bcd_object_set_boolean(object, type, boolean);
	}
	if (!strcasecmp(format, "device"))
		return bcd_object_set_device_text(object, type, text);
	if (!strcasecmp(format, "guid-list"))
		return bcd_object_set_guid_list_text(object, type, text);
	if (ipcbus_value_as_blob(ipcbus_value_get(options, "data"), &length)) {
		const void *blob = ipcbus_value_as_blob(
			ipcbus_value_get(options, "data"), &length);

		return bcd_element_set_binary(element, blob, length);
	}
	(void)data;
	return errno = EINVAL, -1;
}

static int bcd_apply(struct script *script, script_value *args,
			     size_t count, script_value *result)
{
	const char *path, *operation;
	const ipcbus_value *options;
	bcd_store *store = NULL;
	bcd_object *object = NULL;
	int rc = -1;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	operation = ipcbus_value_as_string(args[1].value, NULL);
	options = args[2].value;
	if (!path || !*path || !operation || !options ||
	    ipcbus_value_type(options) != IPCBUS_TYPE_MAP)
		return errno = EINVAL, -1;
	store = bcd_store_open(path, true);
	if (!store)
		return -1;
	if (!strcmp(operation, "create")) {
		const char *description = map_string(options, "description");
		const char *type_text = map_string(options, "type");
		uint64_t type = 0x10200003;

		if (type_text && parse_uint(type_text, UINT32_MAX, &type) < 0 &&
		    !bcd_object_type_parse(type_text, (uint32_t *)&type))
			goto done;
		object = bcd_store_create_object(store, NULL, (uint32_t)type,
			description ? description : "New boot entry");
		if (!object || append_order_object(store, object) < 0)
			goto done;
	} else if (!strcmp(operation, "copy")) {
		const char *description = map_string(options, "description");

		if (object_from_options(store, options, &object) < 0)
			goto done;
		object = bcd_store_copy_object(store, object, NULL, description);
		if (!object || append_order_object(store, object) < 0)
			goto done;
	} else if (!strcmp(operation, "delete")) {
		if (object_from_options(store, options, &object) < 0)
			goto done;
		if (bcd_store_delete_object(store, object) < 0)
			goto done;
	} else if (!strcmp(operation, "default")) {
		if (object_from_options(store, options, &object) < 0)
			goto done;
		if (bcd_store_set_default(store, object) < 0)
			goto done;
	} else if (!strcmp(operation, "move")) {
		bcd_object **order = bcd_store_display_order(store);
		int64_t delta;
		size_t count_order = 0, index = SIZE_MAX;

		if (!order || map_int(options, "delta", &delta) < 0)
			goto move_fail;
		while (order[count_order])
			count_order++;
		for (size_t i = 0; i < count_order; i++)
			if (!strcmp(bcd_object_key(order[i]), map_string(options, "id")))
				index = i;
		if (index == SIZE_MAX || (delta != -1 && delta != 1) ||
		    (delta < 0 && index == 0) ||
		    (delta > 0 && index + 1 >= count_order))
			goto move_fail;
		{
			size_t target = delta < 0 ? index - 1 : index + 1;
			bcd_object *swap = order[target];

			order[target] = order[index];
			order[index] = swap;
			object = order[target];
		}
		if (bcd_store_set_display_order(store, order, count_order) < 0)
			goto move_fail;
		free(order);
		goto commit;
move_fail:
		free(order);
		goto done;
	} else if (!strcmp(operation, "timeout")) {
		int64_t value;

		if (map_int(options, "value", &value) < 0 || value < 0 ||
		    value > UINT32_MAX || bcd_store_set_timeout(store, (uint32_t)value) < 0)
			goto done;
	} else if (!strcmp(operation, "description")) {
		if (object_from_options(store, options, &object) < 0)
			goto done;
		if (bcd_object_set_description(object, map_string(options, "value")) < 0)
			goto done;
	} else if (!strcmp(operation, "path")) {
		if (object_from_options(store, options, &object) < 0)
			goto done;
		if (bcd_object_set_string(object, 0x12000002,
				map_string(options, "value")) < 0)
			goto done;
	} else if (!strcmp(operation, "device")) {
		if (object_from_options(store, options, &object) < 0)
			goto done;
		if (bcd_object_set_device_text(object, 0x11000001,
				map_string(options, "value")) < 0)
			goto done;
	} else if (!strcmp(operation, "locale")) {
		if (object_from_options(store, options, &object) < 0)
			goto done;
		if (set_object_locale(object, map_string(options, "value")) < 0)
			goto done;
	} else if (!strcmp(operation, "app-item")) {
		if (apply_app_item(store, options) < 0)
			goto done;
	} else if (!strcmp(operation, "boot-info")) {
		rc = apply_boot_info(store, options);
		goto done;
	} else if (!strcmp(operation, "boot-data")) {
		if (apply_boot_data(store, options) < 0)
			goto done;
	} else if (!strcmp(operation, "set-element")) {
		if (apply_element(store, options, false) < 0)
			goto done;
	} else if (!strcmp(operation, "delete-element")) {
		if (apply_element(store, options, true) < 0)
			goto done;
	} else {
		errno = EINVAL;
		goto done;
	}
commit:
	rc = bcd_store_commit(store);
done:
	bcd_store_close(store);
	if (rc < 0)
		return -1;
	result->value = ipcbus_value_map();
	if (!result->value)
		return -1;
	if (object)
		map_set_string(result->value, "key", bcd_object_key(object));
	map_set_bool(result->value, "changed", true);
	return 0;
}

static const script_api bcd_apis[] = {
	{"bcd.list", "s", 'v', bcd_list_objects},
	{"bcd.object", "ss", 'v', bcd_object_detail},
	{"bcd.apply", "ssv", 'v', bcd_apply},
};

const script_api *boot_config_model_apis(size_t *count)
{
	if (count)
		*count = sizeof(bcd_apis) / sizeof(*bcd_apis);
	return bcd_apis;
}
