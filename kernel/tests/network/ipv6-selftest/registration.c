/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"ipv6-selftest-private.h"

REGISTER_DRIVER_SELFTEST(ipv6,"ipv6","IPv6 self test",ipv6_selftest,SELFTEST_DEFAULT);
