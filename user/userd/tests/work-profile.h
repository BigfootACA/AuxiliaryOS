/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERD_TEST_WORK_PROFILE_H
#define USERD_TEST_WORK_PROFILE_H

#include "../catalog.h"

int test_work_profile(struct user_store *s, int var, int home,
		      uint32_t parent, uint32_t work);

#endif
