/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Date calculations shared with the built-in calendar application. */

#include <calendar-private.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <string.h>

static int calendar_int(const script_value *arg, int64_t max, int64_t *number)
{
	if (!ipcbus_value_as_int(arg->value, number) || *number < 1 || *number > max) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

static int calendar_date_args(script_value *args, calendar_date *date)
{
	int64_t year, month, day;

	if (calendar_int(&args[0], UINT16_MAX, &year) < 0 ||
	    calendar_int(&args[1], UINT8_MAX, &month) < 0 ||
	    calendar_int(&args[2], UINT8_MAX, &day) < 0)
		return -1;
	*date = (calendar_date){ (uint16_t)year, (uint8_t)month, (uint8_t)day };
	if (!calendar_date_valid(*date)) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

static int calendar_month_days_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	int64_t year, month;

	(void)script;
	(void)count;
	if (calendar_int(&args[0], UINT16_MAX, &year) < 0 ||
	    calendar_int(&args[1], 12, &month) < 0)
		return -1;
	result->value = ipcbus_value_int(
		calendar_month_days((uint16_t)year, (uint8_t)month));
	return result->value ? 0 : -1;
}

static int calendar_weekday_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date;

	(void)script;
	(void)count;
	if (calendar_date_args(args, &date) < 0)
		return -1;
	result->value = ipcbus_value_int(calendar_weekday(date));
	return result->value ? 0 : -1;
}

/* The month over the grid, in the order the locale writes it. */
static int calendar_title_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static const char *const months[12] = {
		N_("January"), N_("February"), N_("March"), N_("April"),
		N_("May"), N_("June"), N_("July"), N_("August"),
		N_("September"), N_("October"), N_("November"), N_("December"),
	};
	int64_t year, month;
	char text[CALENDAR_TEXT_MAX];

	(void)script;
	(void)count;
	if (calendar_int(&args[0], UINT16_MAX, &year) < 0 ||
	    calendar_int(&args[1], 12, &month) < 0)
		return -1;
	if (!strncmp(gui_i18n_get_locale(), "zh", 2))
		snprintf(text, sizeof(text), "%u年%u月",
			(unsigned)year, (unsigned)month);
	else
		snprintf(text, sizeof(text), "%s %u",
			_(months[month - 1]), (unsigned)year);
	result->value = ipcbus_value_string(text);
	return result->value ? 0 : -1;
}

static int calendar_format_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date;
	char text[CALENDAR_TEXT_MAX];

	(void)script;
	(void)count;
	if (calendar_date_args(args, &date) < 0)
		return -1;
	if (!calendar_format(date, text, sizeof(text))) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_string(text);
	return result->value ? 0 : -1;
}

static int calendar_today_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	calendar_date date = calendar_today();
	ipcbus_value *map;

	(void)script;
	(void)args;
	(void)count;
	if (!(map = ipcbus_value_map()))
		return -1;
	if (ipcbus_value_set(map, "year", ipcbus_value_int(date.year)) < 0 ||
	    ipcbus_value_set(map, "month", ipcbus_value_int(date.month)) < 0 ||
	    ipcbus_value_set(map, "day", ipcbus_value_int(date.day)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static const script_api calendar_apis[] = {
	{ "cal.month_days", "ii", 'v', calendar_month_days_api },
	{ "cal.weekday", "iii", 'v', calendar_weekday_api },
	{ "cal.title", "ii", 's', calendar_title_api },
	{ "cal.format", "iii", 's', calendar_format_api },
	{ "cal.today", "", 'v', calendar_today_api },
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	(void)fini_out;
	(void)opaque_out;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	return host->register_apis(
		host->ctx, calendar_apis,
		sizeof(calendar_apis) / sizeof(*calendar_apis), NULL);
}
