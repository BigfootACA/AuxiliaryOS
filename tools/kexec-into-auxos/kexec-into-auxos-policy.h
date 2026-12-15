/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KEXEC_INTO_AUXOS_POLICY_H
#define KEXEC_INTO_AUXOS_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static inline bool kexec_auxos_bad_cmdline(const char *cmdline)
{
	const char *cur = cmdline;

	while (*cur) {
		const char *end;
		size_t len;

		while (*cur == ' ' || (*cur >= '\t' && *cur <= '\r'))
			cur++;
		if (!*cur)
			break;
		end = cur;
		while (*end && *end != ' ' && !(*end >= '\t' && *end <= '\r'))
			end++;
		len = end - cur;
		const char *key = cur;
		size_t klen = len;

		if (klen >= 2 && (key[0] == 'n' || key[0] == 'N') &&
		    (key[1] == 'o' || key[1] == 'O')) {
			key += 2;
			klen -= 2;
		}
		if ((klen == 5 && !memcmp(key, "debug", 5)) ||
		    (klen == 7 && !memcmp(key, "verbose", 7)) ||
		    (klen >= 6 && !memcmp(key, "debug=", 6)) ||
		    (klen >= 8 && !memcmp(key, "verbose=", 8)))
			return true;
		if (len >= 9 && !memcmp(cur, "loglevel=", 9)) {
			char value[32], *stop;
			unsigned long level;
			size_t digits = len - 9;

			if (!digits || digits >= sizeof(value))
				return true;
			memcpy(value, cur + 9, digits);
			value[digits] = 0;
			for (size_t i = 0; i < digits; i++)
				if (value[i] < '0' || value[i] > '9')
					return true;
			level = strtoul(value, &stop, 10);
			if (*stop || level > 6)
				return true;
		}
		cur = end;
	}
	return false;
}

static inline bool kexec_auxos_has_readonly_token(const char *cmdline)
{
	const char *cur = cmdline;
	unsigned int valid = 0;

	while (*cur) {
		const char *end;
		size_t len;

		while (*cur == ' ' || (*cur >= '\t' && *cur <= '\r'))
			cur++;
		if (!*cur)
			break;
		end = cur;
		while (*end && *end != ' ' && !(*end >= '\t' && *end <= '\r'))
			end++;
		len = end - cur;
		if (len >= sizeof("qcom_ufs.readonly=") - 1 &&
		    !memcmp(cur, "qcom_ufs.readonly=", sizeof("qcom_ufs.readonly=") - 1)) {
			if (len != sizeof("qcom_ufs.readonly=1") - 1 || cur[len - 1] != '1')
				return false;
			valid++;
		}
		cur = end;
	}
	return valid == 1;
}

#endif
