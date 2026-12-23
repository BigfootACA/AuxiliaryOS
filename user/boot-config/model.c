// SPDX-License-Identifier: LGPL-3.0-or-later

#include "model.h"
#include "store.h"
#include "../file-stamp.h"
#include <errno.h>
#include <ipcbus.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOCALE_ELEMENT 0x12000005U
#define APP_DEVICE 0x11000001U
#define OS_DEVICE 0x21000001U

static const char *map_string(const ipcbus_value *map, const char *name)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value ? ipcbus_value_as_string(value, NULL) : NULL;
}

static bool map_int(const ipcbus_value *map, const char *name, int64_t *out)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value && ipcbus_value_as_int(value, out);
}

static bool map_bool(const ipcbus_value *map, const char *name, bool *out)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value && ipcbus_value_as_bool(value, out);
}

/* Both containers take the item and free it themselves when they fail. */
static int map_set(ipcbus_value *map, const char *name, ipcbus_value *item)
{
	return ipcbus_value_set(map, name, item) ? (errno = ENOMEM, -1) : 0;
}

static int array_add(ipcbus_value *array, ipcbus_value *item)
{
	return ipcbus_value_append(array, item) ? (errno = ENOMEM, -1) : 0;
}

static int map_set_string(ipcbus_value *map, const char *name, const char *value)
{
	ipcbus_value *item;

	errno = 0;
	item = ipcbus_value_string(value ? value : "");
	/* Only valid UTF-8 makes a string: do not report that as no memory. */
	if (!item)
		return errno = errno ? errno : EILSEQ, -1;
	return map_set(map, name, item);
}

static int map_set_int(ipcbus_value *map, const char *name, int64_t value)
{
	return map_set(map, name, ipcbus_value_int(value));
}

static int map_set_bool(ipcbus_value *map, const char *name, bool value)
{
	return map_set(map, name, ipcbus_value_bool(value));
}

/* A missing element is an empty field; one that cannot be read is flagged. */
static int map_set_element(ipcbus_value *map, const char *name,
			   bcd_object *object, uint32_t type, bool guid_list)
{
	bcd_element *element = bcd_object_element_by_type(object, type);
	char *text = NULL;
	int result;

	if (element)
		text = guid_list ? bcd_element_guid_list_text(element) :
			bcd_element_string(element);
	result = map_set_string(map, name, text);
	free(text);
	return result;
}

static int add_object(ipcbus_value *array, bcd_object *object,
		      bcd_object *default_object)
{
	ipcbus_value *item = ipcbus_value_map();
	char *description = bcd_object_description(object);
	int result = -1;

	if (item && !map_set_string(item, "key", bcd_object_key(object)) &&
	    !map_set_string(item, "type_name", bcd_object_type_name(object)) &&
	    !map_set_string(item, "description", description) &&
	    !map_set_bool(item, "entry", boot_object_is_entry(object)) &&
	    !map_set_bool(item, "is_default", object == default_object)) {
		result = array_add(array, item);
		item = NULL;
	}
	ipcbus_value_free(item);
	free(description);
	return result;
}

static int add_list(ipcbus_value *map, const char *name, bcd_object **objects,
		    bcd_object *default_object)
{
	ipcbus_value *array = ipcbus_value_array();

	for (size_t i = 0; array && objects[i]; i++)
		if (add_object(array, objects[i], default_object) < 0) {
			ipcbus_value_free(array);
			return -1;
		}
	return map_set(map, name, array);
}

static int add_guid(ipcbus_value *map, const char *name, bool present,
		    const bcd_guid *guid)
{
	char text[40] = "";

	if (present)
		bcd_guid_format(guid, text, sizeof(text));
	return map_set_string(map, name, text);
}

static int add_guid_list(ipcbus_value *map, const char *name,
			 const bcd_guid *guids, size_t count)
{
	char *text = bcd_guid_list_text(guids, count);
	int result = text ? map_set_string(map, name, text) : -1;

	free(text);
	return result;
}

static int add_info(ipcbus_value *map, const bcd_boot_info *info)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item ||
	    map_set_string(item, "description", info->description) ||
	    map_set_string(item, "locale", info->locale) ||
	    (info->has_timeout &&
	     map_set_int(item, "timeout_value", info->timeout)) ||
	    map_set_bool(item, "display_boot_menu", info->display_boot_menu) ||
	    map_set_bool(item, "disable_integrity_checks",
		info->disable_integrity_checks) ||
	    map_set_bool(item, "no_error_display", info->no_error_display) ||
	    map_set_bool(item, "attempt_resume", info->attempt_resume) ||
	    map_set_bool(item, "process_custom_actions_first",
		info->process_custom_actions_first) ||
	    map_set_bool(item, "persist_boot_sequence",
		info->persist_boot_sequence) ||
	    map_set_bool(item, "display_advanced_options",
		info->display_advanced_options) ||
	    map_set_bool(item, "display_options_edit", info->display_options_edit) ||
	    add_guid(item, "default_object", info->has_default_object,
		&info->default_object) ||
	    add_guid(item, "resume_object", info->has_resume_object,
		&info->resume_object) ||
	    add_guid_list(item, "display_order", info->display_order,
		info->display_order_count) ||
	    add_guid_list(item, "boot_sequence", info->boot_sequence,
		info->boot_sequence_count) ||
	    add_guid_list(item, "tools_display_order", info->tools_display_order,
		info->tools_display_order_count)) {
		ipcbus_value_free(item);
		return -1;
	}
	return map_set(map, "info", item);
}

static int bcd_list_objects(struct script *script, script_value *args,
			    size_t count, script_value *result)
{
	const char *path;
	bcd_store *store = NULL;
	bcd_object **order = NULL, **items = NULL, *default_object;
	bcd_boot_info info = {0};
	ipcbus_value *map = NULL;
	char stamp[160];
	uint32_t timeout = 0;
	size_t ordered = 0;
	int saved;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !*path)
		return errno = EINVAL, -1;
	/* Taken before the store is read, so a change while reading is noticed. */
	if (user_file_stamp(path, stamp, sizeof(stamp)) < 0 ||
	    !(store = bcd_store_open(path, false)))
		return -1;
	map = ipcbus_value_map();
	order = boot_order(store, &ordered);
	items = bcd_store_app_items(store);
	if (!map || !order || !items)
		goto fail;
	default_object = bcd_store_default_object(store);
	if (map_set_string(map, "stamp", stamp) < 0 ||
	    add_list(map, "entries", order, default_object) < 0 ||
	    add_list(map, "items", items, default_object) < 0)
		goto fail;
	if (!bcd_store_timeout(store, &timeout) &&
	    map_set_int(map, "timeout", timeout) < 0)
		goto fail;
	/* Without it the settings form is not opened: it would show blanks. */
	if (!bcd_store_read_boot_info(store, &info)) {
		if (add_info(map, &info) < 0)
			goto fail;
	} else if (map_set_string(map, "info_error", strerror(errno)) < 0) {
		goto fail;
	}
	bcd_boot_info_clear(&info);
	free(order);
	free(items);
	bcd_store_close(store);
	result->value = map;
	return 0;
fail:
	saved = errno;
	bcd_boot_info_clear(&info);
	ipcbus_value_free(map);
	free(order);
	free(items);
	bcd_store_close(store);
	errno = saved;
	return -1;
}

static int add_device(ipcbus_value *map, const char *name, bcd_object *object,
		      uint32_t type)
{
	bcd_element *element = bcd_object_element_by_type(object, type);
	bcd_device *device = element ? bcd_element_device(element) : NULL;
	ipcbus_value *item = ipcbus_value_map();
	char *text = device ? bcd_device_text(device) : NULL;
	boot_device_fields fields;
	int result = -1;

	boot_device_fields_load(device, &fields);
	if (item && !map_set_bool(item, "present", element != NULL) &&
	    !map_set_string(item, "device", text) &&
	    !map_set_int(item, "form", fields.form) &&
	    !map_set_string(item, "disk", fields.disk) &&
	    !map_set_string(item, "partition", fields.partition) &&
	    !map_set_string(item, "signature", fields.signature) &&
	    !map_set_string(item, "offset", fields.offset) &&
	    !map_set_string(item, "container", fields.container) &&
	    !map_set_string(item, "path", fields.path) &&
	    !map_set_string(item, "options", fields.options)) {
		result = map_set(map, name, item);
		item = NULL;
	}
	ipcbus_value_free(item);
	boot_device_fields_clear(&fields);
	bcd_device_free(device);
	free(text);
	return result;
}

static int add_number(ipcbus_value *map, const char *name, bcd_object *object,
		      uint32_t type)
{
	bcd_element *element = bcd_object_element_by_type(object, type);
	char text[32] = "";

	if (element)
		snprintf(text, sizeof(text), "%llu",
			(unsigned long long)bcd_element_number(element, 0));
	return map_set_string(map, name, text);
}

/* The stored language, and whether it is one the field can hold. */
static int add_locale(ipcbus_value *map, bcd_object *object)
{
	bcd_element *element = bcd_object_element_by_type(object, LOCALE_ELEMENT);
	char *locale = NULL;
	bool invalid = false;
	int result;

	if (element) {
		size_t length = 0;
		void *data = bcd_element_data(element, &length);

		if (data && bcd_locale_validate_utf16(data, length) == 0)
			locale = bcd_element_string(element);
		free(data);
		if (!locale || strlen(locale) > BCD_LOCALE_MAX_LENGTH) {
			free(locale);
			locale = NULL;
			invalid = true;
		}
	}
	result = map_set_string(map, "locale", locale) ||
		map_set_bool(map, "locale_invalid", invalid) ? -1 : 0;
	free(locale);
	return result;
}

static int bcd_object_detail(struct script *script, script_value *args,
			     size_t count, script_value *result)
{
	const char *path, *identifier;
	bcd_store *store = NULL;
	bcd_object *object;
	bcd_element **elements = NULL;
	ipcbus_value *map = NULL;
	char *description = NULL;
	char stamp[160];
	size_t total = 0;
	int saved;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	identifier = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !*path || !identifier)
		return errno = EINVAL, -1;
	if (user_file_stamp(path, stamp, sizeof(stamp)) < 0 ||
	    !(store = bcd_store_open(path, false)))
		return -1;
	object = bcd_store_object(store, identifier);
	if (!object || !(elements = bcd_object_elements(object)))
		goto fail;
	while (elements[total])
		total++;
	map = ipcbus_value_map();
	description = bcd_object_description(object);
	if (!map || map_set_string(map, "stamp", stamp) ||
	    map_set_string(map, "key", bcd_object_key(object)) ||
	    map_set_int(map, "type", bcd_object_type(object)) ||
	    map_set_string(map, "type_name", bcd_object_type_name(object)) ||
	    map_set_string(map, "description", description) ||
	    map_set_int(map, "elements", (int64_t)total) ||
	    map_set_element(map, "path", object, 0x12000002, false) ||
	    map_set_element(map, "root", object, 0x22000002, false) ||
	    map_set_element(map, "inherited", object, 0x14000006, true) ||
	    add_locale(map, object) ||
	    add_number(map, "pass_count", object, 0x25000001) ||
	    add_number(map, "failure_count", object, 0x25000003) ||
	    map_set_bool(map, "resume_custom",
		bcd_object_boolean(object, 0x26000003, false)) ||
	    map_set_bool(map, "resume_debug",
		bcd_object_boolean(object, 0x26000006, false)) ||
	    add_device(map, "application", object, APP_DEVICE) ||
	    add_device(map, "os", object, OS_DEVICE))
		goto fail;
	free(description);
	free(elements);
	bcd_store_close(store);
	result->value = map;
	return 0;
fail:
	saved = errno;
	free(description);
	free(elements);
	ipcbus_value_free(map);
	bcd_store_close(store);
	errno = saved;
	return -1;
}

static int set_info_bool(const ipcbus_value *options, const char *name,
			 bool *field, unsigned int bit, unsigned int *fields)
{
	if (!ipcbus_value_get(options, name))
		return 0;
	if (!map_bool(options, name, field))
		return errno = EINVAL, -1;
	*fields |= bit;
	return 0;
}

static int set_info_reference(bcd_store *store, const ipcbus_value *options,
			      const char *name, bool *present, bcd_guid *guid,
			      unsigned int bit, unsigned int *fields)
{
	const char *text = map_string(options, name);
	bcd_object *object;

	if (!text)
		return 0;
	*fields |= bit;
	*present = *text != 0;
	if (!*present)
		return 0;
	object = bcd_store_object(store, text);
	if (!object)
		return -1;
	*guid = *bcd_object_guid(object);
	return 0;
}

static int set_info_list(const ipcbus_value *options, const char *name,
			 bool *present, bcd_guid **guids, size_t *count,
			 unsigned int bit, unsigned int *fields)
{
	const char *text = map_string(options, name);
	bcd_guid *parsed = NULL;
	size_t found = 0;

	if (!text)
		return 0;
	if (bcd_guid_list_parse(text, &parsed, &found) < 0)
		return -1;
	bcd_guid_list_free(*guids);
	*guids = parsed;
	*count = found;
	*present = true;
	*fields |= bit;
	return 0;
}

/* Only the settings the form changed are sent, and only those are written. */
static int apply_boot_info(bcd_store *store, const ipcbus_value *options)
{
	bcd_boot_info info = {0};
	const char *text;
	unsigned int fields = 0;
	int64_t number;
	int result = -1, saved;

	if (bcd_store_read_boot_info(store, &info) < 0)
		return -1;
	text = map_string(options, "description");
	if (text) {
		free(info.description);
		info.description = strdup(text);
		if (!info.description)
			goto done;
		fields |= BCD_INFO_DESCRIPTION;
	}
	text = map_string(options, "locale");
	if (text) {
		free(info.locale);
		info.locale = *text ? strdup(text) : NULL;
		if (*text && !info.locale)
			goto done;
		fields |= BCD_INFO_LOCALE;
	}
	if (ipcbus_value_get(options, "timeout")) {
		if (!map_int(options, "timeout", &number) || number < 0 ||
		    number > UINT32_MAX) {
			errno = EINVAL;
			goto done;
		}
		info.has_timeout = true;
		info.timeout = (uint32_t)number;
		fields |= BCD_INFO_TIMEOUT;
	}
	if (set_info_bool(options, "display_boot_menu", &info.display_boot_menu,
		BCD_INFO_DISPLAY_MENU, &fields) ||
	    set_info_bool(options, "no_error_display", &info.no_error_display,
		BCD_INFO_NO_ERROR_DISPLAY, &fields) ||
	    set_info_bool(options, "attempt_resume", &info.attempt_resume,
		BCD_INFO_ATTEMPT_RESUME, &fields) ||
	    set_info_bool(options, "process_custom_actions_first",
		&info.process_custom_actions_first,
		BCD_INFO_PROCESS_ACTIONS, &fields) ||
	    set_info_bool(options, "persist_boot_sequence",
		&info.persist_boot_sequence, BCD_INFO_PERSIST_SEQUENCE, &fields) ||
	    set_info_bool(options, "disable_integrity_checks",
		&info.disable_integrity_checks,
		BCD_INFO_INTEGRITY_CHECKS, &fields) ||
	    set_info_bool(options, "display_advanced_options",
		&info.display_advanced_options,
		BCD_INFO_ADVANCED_OPTIONS, &fields) ||
	    set_info_bool(options, "display_options_edit",
		&info.display_options_edit, BCD_INFO_OPTIONS_EDIT, &fields) ||
	    set_info_reference(store, options, "default_object",
		&info.has_default_object, &info.default_object,
		BCD_INFO_DEFAULT, &fields) ||
	    set_info_reference(store, options, "resume_object",
		&info.has_resume_object, &info.resume_object,
		BCD_INFO_RESUME, &fields) ||
	    set_info_list(options, "display_order", &info.has_display_order,
		&info.display_order, &info.display_order_count,
		BCD_INFO_DISPLAY_ORDER, &fields) ||
	    set_info_list(options, "boot_sequence", &info.has_boot_sequence,
		&info.boot_sequence, &info.boot_sequence_count,
		BCD_INFO_BOOT_SEQUENCE, &fields) ||
	    set_info_list(options, "tools_display_order",
		&info.has_tools_display_order, &info.tools_display_order,
		&info.tools_display_order_count, BCD_INFO_TOOLS_ORDER, &fields))
		goto done;
	result = fields ? bcd_store_write_boot_info_fields(store, &info, fields) : 0;
done:
	saved = errno;
	bcd_boot_info_clear(&info);
	errno = saved;
	return result;
}

static int apply_app_item(bcd_object *object, const ipcbus_value *options)
{
	boot_app_item item = {
		.title = map_string(options, "description"),
		.path = map_string(options, "path"),
		.root = map_string(options, "root"),
		.locale = map_string(options, "locale"),
		.inherited = map_string(options, "inherited"),
		.pass = map_string(options, "pass_count"),
		.failure = map_string(options, "failure_count"),
		.resume_custom = -1,
		.resume_debug = -1,
	};
	bool checked;

	if (map_bool(options, "resume_custom", &checked))
		item.resume_custom = checked;
	if (map_bool(options, "resume_debug", &checked))
		item.resume_debug = checked;
	return boot_app_item_apply(object, &item);
}

static int apply_boot_data(bcd_object *object, const ipcbus_value *options)
{
	const char *element = map_string(options, "element");
	const char *disk = map_string(options, "disk");
	const char *partition = map_string(options, "partition");
	const char *signature = map_string(options, "signature");
	const char *offset = map_string(options, "offset");
	boot_device_fields fields = {0};
	int64_t form;
	char *text;
	int result, saved;

	if (!element || !map_int(options, "form", &form) || form < 0)
		return errno = EINVAL, -1;
	fields.form = (uint32_t)form;
	if ((disk && strlen(disk) >= sizeof(fields.disk)) ||
	    (partition && strlen(partition) >= sizeof(fields.partition)) ||
	    (signature && strlen(signature) >= sizeof(fields.signature)) ||
	    (offset && strlen(offset) >= sizeof(fields.offset)))
		return errno = EINVAL, -1;
	snprintf(fields.disk, sizeof(fields.disk), "%s", disk ? disk : "");
	snprintf(fields.partition, sizeof(fields.partition), "%s",
		partition ? partition : "");
	snprintf(fields.signature, sizeof(fields.signature), "%s",
		signature ? signature : "");
	snprintf(fields.offset, sizeof(fields.offset), "%s", offset ? offset : "");
	fields.container = (char *)map_string(options, "container");
	fields.path = (char *)map_string(options, "path");
	fields.options = (char *)map_string(options, "options");
	if (!fields.container || !fields.path || !fields.options)
		return errno = EINVAL, -1;
	text = boot_device_compose(&fields);
	if (!text)
		return -1;
	result = boot_device_save(object,
		strcmp(element, "os") ? APP_DEVICE : OS_DEVICE, text);
	saved = errno;
	free(text);
	errno = saved;
	return result;
}

/* A description, path, device or language edited on its own. */
static int apply_field(bcd_object *object, const char *operation,
		       const char *value)
{
	bcd_element *element;

	if (!value)
		return errno = EINVAL, -1;
	if (!strcmp(operation, "description"))
		return bcd_object_set_description(object, value);
	if (!strcmp(operation, "path"))
		return bcd_object_set_string(object, 0x12000002, value);
	if (!strcmp(operation, "device"))
		return bcd_object_set_device_text(object, APP_DEVICE, value);
	if (*value) {
		if (bcd_locale_validate(value, strlen(value)) < 0)
			return -1;
		return bcd_object_set_string(object, LOCALE_ELEMENT, value);
	}
	element = bcd_object_element_by_type(object, LOCALE_ELEMENT);
	return element ? bcd_object_delete_element(object, element) : 0;
}

static int set_order(bcd_store *store, bcd_object **order, size_t count,
		     bcd_object *added)
{
	bcd_object **next = realloc(order, (count + 2) * sizeof(*next));
	int result;

	if (!next) {
		free(order);
		return -1;
	}
	if (added)
		next[count++] = added;
	next[count] = NULL;
	result = bcd_store_set_display_order(store, next, count);
	free(next);
	return result;
}

/* Delete, default and move take only an entry the list offers. */
static int apply_entry(bcd_store *store, const char *operation,
		       bcd_object *object, const ipcbus_value *options)
{
	size_t count = 0, index = SIZE_MAX;
	bcd_object **order = boot_order(store, &count), *swap;
	int64_t delta;

	if (!order)
		return -1;
	for (size_t i = 0; i < count; i++)
		if (order[i] == object)
			index = i;
	if (index == SIZE_MAX || !boot_object_is_entry(object)) {
		free(order);
		return errno = EPERM, -1;
	}
	if (!strcmp(operation, "move")) {
		if (!map_int(options, "delta", &delta) ||
		    (delta != -1 && delta != 1) || (delta < 0 && !index) ||
		    (delta > 0 && index + 1 >= count)) {
			free(order);
			return errno = EINVAL, -1;
		}
		swap = order[index + delta];
		order[index + delta] = order[index];
		order[index] = swap;
		return set_order(store, order, count, NULL);
	}
	free(order);
	if (!strcmp(operation, "delete"))
		return bcd_store_delete_object(store, object);
	return bcd_store_set_default(store, object);
}

static int apply_new(bcd_store *store, const char *operation,
		     const ipcbus_value *options, bcd_object **object)
{
	const char *description = map_string(options, "description");
	bool create = !strcmp(operation, "create");
	size_t count = 0;
	bcd_object **order;

	if (!description)
		return errno = EINVAL, -1;
	if (!create && !boot_object_is_entry(*object))
		return errno = EPERM, -1;
	order = boot_order(store, &count);
	if (!order)
		return -1;
	*object = create ?
		bcd_store_create_object(store, NULL, 0x10200003, description) :
		bcd_store_copy_object(store, *object, NULL, description);
	if (!*object) {
		free(order);
		return -1;
	}
	return set_order(store, order, count, *object);
}

static int bcd_apply(struct script *script, script_value *args,
		     size_t count, script_value *result)
{
	const char *path, *operation, *identifier, *expected;
	const ipcbus_value *options;
	bcd_store *store = NULL;
	bcd_object *object = NULL;
	char stamp[160], key[40] = "";
	bool unsynced = false;
	int rc = -1, saved;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	operation = ipcbus_value_as_string(args[1].value, NULL);
	options = args[2].value;
	if (!path || !*path || !operation || !options ||
	    ipcbus_value_type(options) != IPCBUS_TYPE_MAP)
		return errno = EINVAL, -1;
	/* The script shows what it read; a changed file is read again first. */
	expected = map_string(options, "stamp");
	store = bcd_store_open(path, true);
	if (!store)
		return -1;
	/*
	 * Checked after reading: what was read is then what was shown, and the
	 * commit refuses a change made from here on.
	 */
	if (user_file_stamp(path, stamp, sizeof(stamp)) < 0)
		goto done;
	if (!expected || strcmp(stamp, expected)) {
		errno = ESTALE;
		goto done;
	}
	identifier = map_string(options, "id");
	if (identifier && !(object = bcd_store_object(store, identifier)))
		goto done;
	if (!strcmp(operation, "create")) {
		rc = apply_new(store, operation, options, &object);
	} else if (!strcmp(operation, "boot-info")) {
		rc = apply_boot_info(store, options);
	} else if (!strcmp(operation, "timeout")) {
		int64_t value;

		if (map_int(options, "value", &value) && value >= 0 &&
		    value <= UINT32_MAX)
			rc = bcd_store_set_timeout(store, (uint32_t)value);
		else
			errno = EINVAL;
	} else if (!object) {
		errno = EINVAL;
	} else if (!strcmp(operation, "copy")) {
		rc = apply_new(store, operation, options, &object);
	} else if (!strcmp(operation, "delete") || !strcmp(operation, "default") ||
		   !strcmp(operation, "move")) {
		/* Deleting frees the object: take what the result needs first. */
		if (strcmp(operation, "delete"))
			snprintf(key, sizeof(key), "%s", bcd_object_key(object));
		rc = apply_entry(store, operation, object, options);
		object = NULL;
	} else if (!strcmp(operation, "app-item")) {
		rc = apply_app_item(object, options);
	} else if (!strcmp(operation, "boot-data")) {
		rc = apply_boot_data(object, options);
	} else if (!strcmp(operation, "description") || !strcmp(operation, "path") ||
		   !strcmp(operation, "device") || !strcmp(operation, "locale")) {
		rc = apply_field(object, operation, map_string(options, "value"));
	} else {
		errno = EINVAL;
	}
	if (rc == 0 && object)
		snprintf(key, sizeof(key), "%s", bcd_object_key(object));
	/* Nothing is written when the operation changed nothing. */
	if (rc == 0) {
		bool pending = bcd_store_dirty(store);

		rc = bcd_store_commit(store);
		/* A replaced file which could not be flushed is still a change. */
		if (rc < 0 && pending && !bcd_store_dirty(store))
			rc = 0, unsynced = true;
	}
done:
	saved = errno;
	bcd_store_close(store);
	errno = saved;
	if (rc < 0)
		return -1;
	result->value = ipcbus_value_map();
	if (!result->value || map_set_string(result->value, "key", key) < 0 ||
	    map_set_bool(result->value, "unsynced", unsynced) < 0)
		return -1;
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
