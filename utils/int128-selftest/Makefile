# SPDX-License-Identifier: LGPL-3.0-or-later
HOSTCC ?= gcc
TOPDIR ?= $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
O ?= $(TOPDIR)/build-int128-selftest

$(O)/int128-selftest: $(TOPDIR)/utils/int128-selftest/int128-selftest.c $(TOPDIR)/include/int128.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu23 -O2 -Wall -Wextra -Werror -I$(TOPDIR)/include $< -o $@

.PHONY: test
test: $(O)/int128-selftest
	$<
