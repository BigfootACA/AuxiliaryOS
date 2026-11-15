// SPDX-License-Identifier: LGPL-3.0-or-later
#include "vm-host.h"
#include <stdarg.h>

void vm_error(char *error, size_t size, const char *format, ...)
{
	va_list args;

	if (!error || !size)
		return;
	va_start(args, format);
	vsnprintf(error, size, format, args);
	va_end(args);
}
