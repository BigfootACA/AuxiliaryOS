mac-options-stamp := $(O)/.mac-options
$(mac-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' 'MAC_POLICY_TEST_KEY=$(MAC_POLICY_TEST_KEY)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi
$(O)/kernel/security/mac/test.c.o $(O)/kernel/security/mac/update-test.c.o: $(mac-options-stamp)
ifeq ($(MAC_POLICY_TEST_KEY),1)
ifneq ($(TEST_FIXTURES),1)
$(error MAC_POLICY_TEST_KEY requires TEST_FIXTURES=1)
endif
ifneq ($(strip $(MAC_POLICY_PUBLIC_KEY)),)
$(error MAC_POLICY_TEST_KEY cannot use a custom MAC_POLICY_PUBLIC_KEY)
endif
MAC_POLICY_PUBLIC_KEY := $(O)/security/test-policy.pub
target-flags-kernel-security-mac += -DMAC_POLICY_TEST_KEY
mac-fixtures := test-policy.pub test-policy.bin test-policy.sig \
	test-tampered.bin test-malformed.bin test-malformed.sig
mac-fixture-sources := $(TOPDIR)/utils/mac-policy-fixtures.c \
	$(TOPDIR)/libs/monocypher/upstream/src/monocypher.c \
	$(TOPDIR)/libs/monocypher/upstream/src/optional/monocypher-ed25519.c \
	$(TOPDIR)/libs/mbedtls/upstream/library/sha256.c \
	$(TOPDIR)/libs/mbedtls/upstream/library/platform_util.c
$(O)/utils/mac-policy-fixtures: $(mac-fixture-sources)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu23 -O2 -Wall -Wextra -Werror \
		-I$(TOPDIR)/libs/monocypher/upstream/src \
		-I$(TOPDIR)/libs/monocypher/upstream/src/optional \
		-I$(TOPDIR)/libs/mbedtls/upstream/include \
		-DMBEDTLS_CONFIG_FILE='"$(TOPDIR)/utils/secpolc/mbedtls-config.h"' $^ -o $@
$(addprefix $(O)/security/,$(mac-fixtures)) &: $(O)/utils/mac-policy-fixtures $(O)/security/policy.bin
	@mkdir -p $(O)/security
	$(O)/utils/mac-policy-fixtures $(O)/security/policy.bin $(O)/security
endif
