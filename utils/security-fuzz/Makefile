security-fuzz-flags := -std=gnu23 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer
security-fuzz-sources := $(TOPDIR)/kernel/task/perm-acl.c \
	$(TOPDIR)/kernel/ipc/ipcbus/name.c $(TOPDIR)/utils/security-fuzz/security-fuzz.c

$(O)/utils/security-fuzz/security-fuzz: $(security-fuzz-sources) \
	$(TOPDIR)/include/kernel/task/perm-acl.h \
	$(TOPDIR)/include/kernel/ipc/ipcbus-name.h
	@mkdir -p $(@D)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) $(security-fuzz-flags) -I$(TOPDIR)/utils/security-fuzz/include \
		-I$(TOPDIR)/include -idirafter $(TOPDIR)/include/stdc \
		$(security-fuzz-sources) -o $@

security-fuzz: $(O)/utils/security-fuzz/security-fuzz
	$< --iterations $(SECURITY_FUZZ_ITERATIONS)
.PHONY: security-fuzz
