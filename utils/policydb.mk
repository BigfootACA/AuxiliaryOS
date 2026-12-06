policydb-sources := $(TOPDIR)/kernel/security/mac/policy.c \
	$(TOPDIR)/kernel/security/mac/context.c $(TOPDIR)/kernel/security/mac/expression.c \
	$(TOPDIR)/kernel/security/mac/hash.c $(TOPDIR)/utils/policydb-test.c \
	$(TOPDIR)/libs/mbedtls/upstream/library/sha256.c \
	$(TOPDIR)/libs/mbedtls/upstream/library/platform_util.c
$(O)/utils/policydb-test: $(policydb-sources) $(TOPDIR)/include/kernel/security/policy.h \
	$(TOPDIR)/kernel/security/mac/policy-private.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu23 -g -O1 -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-DMAC_POLICY_HOST -I$(TOPDIR)/include \
		-I$(TOPDIR)/libs/mbedtls/upstream/include \
		-DMBEDTLS_CONFIG_FILE='"$(TOPDIR)/utils/secpolc/mbedtls-config.h"' \
		$(policydb-sources) -o $@

policydb-selftest: $(O)/utils/policydb-test $(O)/utils/secpolc
	@mkdir -p $(O)/policydb-tests
	$(O)/utils/secpolc -o $(O)/policydb-tests/policy.bin $(TOPDIR)/tests/secpolc/base.te
	python3 $(TOPDIR)/tests/secpolc/make-corpus.py $(O)/policydb-tests/policy.bin $(O)/policydb-tests/corpus
	POLICYDB_TEST=$(O)/utils/policydb-test python3 $(TOPDIR)/tests/secpolc/test_policydb.py $(O)/policydb-tests/corpus
	cat $(TOPDIR)/tests/secpolc/base.te $(TOPDIR)/tests/secpolc/policydb-extra.te > $(O)/policydb-tests/extra.te
	$(O)/utils/secpolc -o $(O)/policydb-tests/extra.bin $(O)/policydb-tests/extra.te
	$(O)/utils/policydb-test $(O)/policydb-tests/extra.bin 0
.PHONY: policydb-selftest
