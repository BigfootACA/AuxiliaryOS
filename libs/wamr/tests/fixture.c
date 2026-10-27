// SPDX-License-Identifier: LGPL-3.0-or-later
#ifdef WASM_LOOP
static volatile unsigned int counter;
int script_main(void)
{
	for (;;)
		counter++;
}
#else
int script_main(void)
{
	volatile unsigned int value = 7;

	return value * 6 == 42 ? 0 : 1;
}
#endif
