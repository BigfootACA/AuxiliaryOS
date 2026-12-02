/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dyndbg-selftest"
#include <defines.h>
#include <errno.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/dyndbg.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

#define DYNDBG_PAGINATION_SITE_COUNT 900U

static dyndbg_site dyndbg_test_site cdecl_attr(section(".dyndbg"),used,
	aligned(sizeof(void *)))={
	.module="dyndbg-selftest",.file="kernel/tests/kernel/dyndbg-selftest.c",
	.function="dyndbg_test",.line=123,.format="dyndbg test format",.flags=0,
};
static char dyndbg_saved_cmdline[8192];
static dyndbg_site dyndbg_pagination_sites[DYNDBG_PAGINATION_SITE_COUNT];

static void dyndbg_pagination_sites_init(void){
	for(size_t i=0;i<DYNDBG_PAGINATION_SITE_COUNT;i++)
		dyndbg_pagination_sites[i]=(dyndbg_site){
			.module="dyndbg-pagination-selftest",
			.file="kernel/tests/kernel/dyndbg-pagination-fixture.c",
			.function="dyndbg_pagination_fixture",
			.line=(unsigned)i+1U,
			.format="dynamic debug pagination fixture format with bounded page output",
		};
	int r = dyndbg_register_module("dyndbg-pagination-selftest",
		dyndbg_pagination_sites, DYNDBG_PAGINATION_SITE_COUNT);
	if (r)
		log_error("register dynamic debug pagination fixture failed: %d", r);
}
KERNEL_CONSTRUCTOR(dyndbg_pagination_sites_init);

static void dyndbg_emit_probe(void){
	log_debug("dyndbg-disabled-overhead-probe");
}

static int dyndbg_probe_record(const log_record_info *record,void *priv){
	bool *found=priv;
	static const char text[]="dyndbg-disabled-overhead-probe";
	if(record->length>=sizeof(text)-1&&
		strstr(record->message,text))*found=true;
	return 0;
}

static bool dyndbg_probe_logged(uint64_t after){
	size_t count,lost;
	log_state state;
	bool found=false;
	(void)log_records_after(after,true,256,dyndbg_probe_record,&found,
		&count,&lost,&state);
	return found;
}

#define DYNDBG_SELFTEST_FAIL(_condition, _step) do {\
	if (!r && (_condition)) {\
		r = EIO;\
		failed_at = _step;\
	} \
} while (0)

static int dyndbg_selftest(void)
{
	log_level saved = log_level_get();
	unsigned int original = __atomic_load_n(&dyndbg_test_site.flags,
					    __ATOMIC_ACQUIRE);
	size_t changed = 0;
	const char *failed_at = NULL;
	int r = 0;
	static const char query[] =
		"file *dyndbg-selftest.c func dyndbg_test line 123-124 +pflm";

	DYNDBG_SELFTEST_FAIL(dyndbg_apply(query, 0, &changed) || !changed,
		"initial query");
	DYNDBG_SELFTEST_FAIL(!dyndbg_site_enabled(&dyndbg_test_site),
		"initial query flags");
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_test +x", 0,
					  &changed) != EINVAL ||
			!dyndbg_site_enabled(&dyndbg_test_site), "invalid flag query");
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("line 124-123 +p", 0, &changed) != EINVAL,
		"invalid line range");
	__atomic_store_n(&dyndbg_test_site.flags, 0, __ATOMIC_RELEASE);
	DYNDBG_SELFTEST_FAIL(__atomic_load_n(&dyndbg_test_site.flags,
					    __ATOMIC_ACQUIRE) != 0,
		"command-line site starts disabled");
	cmdline_copy(dyndbg_saved_cmdline, sizeof(dyndbg_saved_cmdline));
	cmdline_set("dyndbg=\"file *dyndbg-selftest.c line 123 =p\"", 0);
	dyndbg_cmdline_apply();
	DYNDBG_SELFTEST_FAIL(!dyndbg_site_enabled(&dyndbg_test_site) ||
		__atomic_load_n(&dyndbg_test_site.flags, __ATOMIC_ACQUIRE) !=
		(DYNDBG_PRINT | DYNDBG_EXPLICIT), "long command-line token");
	cmdline_set(dyndbg_saved_cmdline, 0);
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_test -p", 0,
					  &changed),
		"disable query");
	DYNDBG_SELFTEST_FAIL(dyndbg_site_enabled(&dyndbg_test_site), "disable flags");
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_test +p", 0,
					  &changed),
		"enable query");
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_test =p", 0,
					  &changed),
		"replace query");
	DYNDBG_SELFTEST_FAIL(__atomic_load_n(&dyndbg_test_site.flags,
					    __ATOMIC_ACQUIRE) !=
		(DYNDBG_PRINT | DYNDBG_EXPLICIT), "replace flags");
	__atomic_store_n(&dyndbg_test_site.flags, 0, __ATOMIC_RELEASE);
	DYNDBG_SELFTEST_FAIL(log_level_set(LOG_INFO), "set INFO log level");
	log_state state;

	log_state_get(&state);
	dyndbg_emit_probe();
	DYNDBG_SELFTEST_FAIL(dyndbg_probe_logged(state.next_sequence - 1),
		"disabled site logged");
	DYNDBG_SELFTEST_FAIL(log_level_set(LOG_DEBUG), "set DEBUG log level");
	DYNDBG_SELFTEST_FAIL(!dyndbg_site_enabled(&dyndbg_test_site),
		"global DEBUG level");
	log_state_get(&state);
	dyndbg_emit_probe();
	DYNDBG_SELFTEST_FAIL(!dyndbg_probe_logged(state.next_sequence - 1),
		"global DEBUG did not log");
	DYNDBG_SELFTEST_FAIL(log_level_set(LOG_INFO), "restore INFO log level");
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_emit_probe +p",
					  0, &changed),
		"enable probe query");
	log_state_get(&state);
	dyndbg_emit_probe();
	DYNDBG_SELFTEST_FAIL(!dyndbg_probe_logged(state.next_sequence - 1),
		"enabled site did not log");
	DYNDBG_SELFTEST_FAIL(dyndbg_apply("file *dyndbg-selftest.c func dyndbg_emit_probe -p",
					  0, &changed),
		"disable probe query");
	log_state_get(&state);
	dyndbg_emit_probe();
	DYNDBG_SELFTEST_FAIL(dyndbg_probe_logged(state.next_sequence - 1),
		"disabled probe logged");
	__atomic_store_n(&dyndbg_test_site.flags, original, __ATOMIC_RELEASE);
	(void)log_level_set(saved);
	if (r)
		log_error("dynamic debug selftest failed at %s",
			  failed_at ?: "unknown step");
	if (!r)
		log_info("dynamic debug query, range, invalid-input and loglevel tests passed");
	return r;
}
#undef DYNDBG_SELFTEST_FAIL

static int dyndbg_rule_limit_test(void)
{
	static const char query[] = "module dyndbg-rule-limit-test +p";
	dyndbg_site site = {
		.file = __FILE__, .function = __func__, .line = __LINE__,
		.format = "dyndbg rule limit fixture",
	};
	const char *module = "dyndbg-rule-limit-test";
	size_t changed;
	int r;

	for (unsigned int i = 0; i < 257; i++) {
		r = dyndbg_apply(query, 0, NULL);
		if (r)
			return r;
	}
	r = dyndbg_register_module(module, &site, 1);
	if (r)
		return r;
	if (!dyndbg_site_enabled(&site))
		r = EIO;
	if (!r)
		r = dyndbg_apply("module dyndbg-rule-limit-test -p", 0, &changed);
	if (!r && (changed != 1 || dyndbg_site_enabled(&site)))
		r = EIO;
	dyndbg_unregister_module(&site, 1);
	return r;
}

static int dyndbg_long_prefix_test(void)
{
	char function[257];
	dyndbg_site site = {
		.function = function, .line = 123,
		.flags = DYNDBG_SHOW_FUNCTION | DYNDBG_SHOW_LINE,
	};
	log_state state;

	memset(function, 'f', sizeof(function) - 1);
	function[sizeof(function) - 1] = '\0';
	log_state_get(&state);
	dyndbg_log_printf(&site, "%s", "dyndbg-disabled-overhead-probe");
	return dyndbg_probe_logged(state.next_sequence - 1) ? 0 : EIO;
}

REGISTER_DRIVER_SELFTEST(dyndbg,"dyndbg","dynamic debug query and call-site controls",
	dyndbg_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(dyndbg_rule_limit, "dyndbg-rule-limit",
	"dynamic debug rule limit", dyndbg_rule_limit_test, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(dyndbg_long_prefix, "dyndbg-long-prefix",
	"dynamic debug long metadata prefix", dyndbg_long_prefix_test, SELFTEST_DEFAULT);
