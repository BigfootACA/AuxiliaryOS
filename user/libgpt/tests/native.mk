TOPDIR := $(CURDIR)
ifndef O
$(error Set O to the session's build directory)
endif

NATIVE_CC ?= cc
GPT_TESTS := $(TOPDIR)/user/libgpt/tests
GPT_SOURCE := $(TOPDIR)/user/libgpt
NATIVE_FLAGS := -Wall -Wextra -Werror -idirafter $(TOPDIR)/include/stdc -I$(TOPDIR)/include -I$(GPT_SOURCE)
GPT_BINARIES := $(addprefix $(O)/gpt-test-,extension create alignment write-failure invalid-commit shrink recover)

$(O)/gpt-test-recover: NATIVE_FLAGS += -g -fsanitize=address,undefined -fno-sanitize-recover=all

$(O)/gpt-test-%: $(GPT_TESTS)/%.c $(GPT_SOURCE)/gpt.c $(GPT_SOURCE)/gpt.h $(GPT_TESTS)/crc-adapter.c
	@mkdir -p $(O)
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) $(if $(filter write-failure,$*),-Wl$(comma)--wrap=pwrite -Wl$(comma)--wrap=pread) -o $@

$(O)/gpt-test-shrink: $(GPT_TESTS)/shrink.c $(GPT_SOURCE)/gpt.c \
		$(GPT_SOURCE)/shrink.c $(GPT_SOURCE)/gpt.h $(GPT_TESTS)/crc-adapter.c
	@mkdir -p $(O)
	$(NATIVE_CC) $(NATIVE_FLAGS) $(filter %.c,$^) \
		-Wl$(comma)--wrap=pread -Wl$(comma)--wrap=pwrite \
		-Wl$(comma)--wrap=fsync -Wl$(comma)--wrap=fstat \
		-Wl$(comma)--wrap=ioctl -Wl$(comma)--wrap=malloc \
		-Wl$(comma)--wrap=free -o $@
comma := ,
.PHONY: all test run
all: $(GPT_BINARIES)
test: all
	$(MAKE) -f $(GPT_TESTS)/native.mk O=$(O) run
run:
	python3 $(GPT_TESTS)/fixture.py $(O)/gpt-test-extension $(O)
	python3 $(GPT_TESTS)/fixture.py $(O)/gpt-test-create $(O) blank
	python3 $(GPT_TESTS)/fixture.py $(O)/gpt-test-write-failure $(O)
	$(O)/gpt-test-shrink $(O)
	python3 $(GPT_TESTS)/fixture.py $(O)/gpt-test-write-failure $(O) blank
	@set -e; image=$$(mktemp $(O)/gpt-test.XXXXXX); trap 'rm -f "$$image"' EXIT; \
		truncate -s 32M "$$image"; $(O)/gpt-test-alignment "$$image"; \
		truncate -s 0 "$$image"; truncate -s 32M "$$image"; \
		$(O)/gpt-test-invalid-commit "$$image"; \
		$(O)/gpt-test-recover "$$image"
