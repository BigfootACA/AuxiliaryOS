// SPDX-License-Identifier: (GPL-2.0-or-later OR BSD-2-Clause)
#include <libfdt.h>

int main(void)
{
	fdt32_t v32 = cpu_to_fdt32(0x12345678);
	fdt64_t v64 = cpu_to_fdt64(0x0123456789abcdefULL);

	if (fdt32_to_cpu(v32) != 0x12345678)
		return 1;
	if (fdt64_to_cpu(v64) != 0x0123456789abcdefULL)
		return 2;
	if (fdt32_to_cpu(0) != 0)
		return 3;
	return 0;
}
