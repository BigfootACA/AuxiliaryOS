// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <limits.h>
#include <kernel/core/driver.h>
#include <kernel/core/of-tree.h>
#include <kernel/sensors/sensor.h>

static int sensor_matrix_decimal(const char *text, int64_t *result)
{
	uint64_t whole = 0, fraction = 0, scale = 100000;
	uint64_t magnitude, limit;
	bool negative = false, have_digit = false;

	if (!text || !result)
		return EINVAL;
	if (*text == '-' || *text == '+')
		negative = *text++ == '-';
	while (*text >= '0' && *text <= '9') {
		unsigned int digit = *text++ - '0';

		have_digit = true;
		if (whole > ((uint64_t)INT64_MAX / 1000000 - digit) / 10)
			return ERANGE;
		whole = whole * 10 + digit;
	}
	if (*text == '.') {
		text++;
		while (*text >= '0' && *text <= '9') {
			have_digit = true;
			fraction += (unsigned int)(*text++ - '0') * scale;
			scale /= 10;
		}
	}
	if (!have_digit || *text)
		return EINVAL;
	magnitude = whole * 1000000 + fraction;
	limit = (uint64_t)INT64_MAX + (negative ? 1U : 0U);
	if (magnitude > limit)
		return ERANGE;
	if (negative && magnitude == (uint64_t)INT64_MAX + 1U)
		*result = INT64_MIN;
	else
		*result = negative ? -(int64_t)magnitude : (int64_t)magnitude;
	return 0;
}

int sensor_mount_matrix(struct sensor_device *sensor, int64_t matrix[9])
{
	of_node *node;

	if (!sensor || !sensor->dev || !matrix)
		return EINVAL;
	node = &sensor->dev->of;
	if (!of_read_bool(node, "mount-matrix")) {
		for (unsigned int index = 0; index < 9; index++)
			matrix[index] = index % 4 ? 0 : 1000000;
		return 0;
	}
	if (of_count_string(node, "mount-matrix") != 9)
		return EINVAL;
	for (unsigned int index = 0; index < 9; index++) {
		const char *text =
			of_property_string(node, "mount-matrix", index, NULL);
		int r = sensor_matrix_decimal(text, &matrix[index]);

		if (r)
			return r;
	}
	return 0;
}
