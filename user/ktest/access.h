/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTEST_ACCESS_H
#define KTEST_ACCESS_H
#include<stdbool.h>

typedef struct access_test{
	const char*name;
	void(*run)(void);
	struct access_test*next;
}access_test;

extern void ktest_access_register(access_test*test);
extern bool ktest_access_run(const char*name);

#define KTEST_ACCESS(id,label,fn) \
	static access_test id={.name=label,.run=fn}; \
	static void __attribute__((constructor)) id##_register(void){ \
		ktest_access_register(&id); \
	}
#endif
