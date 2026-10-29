TOPDIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../../../..)
FIXTURE_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
USB_DT_REFERENCE ?= /mnt/linux-mainline
USB_POSTED_DTS ?=
USB_BOARD_DTS ?=
O ?= $(TOPDIR)
DTC ?= dtc
CPP ?= aarch64-linux-gnu-gcc
BUILD := $(O)/usb-fixtures

MAINLINE_SOCS := msm8916 msm8998 sdm660 sdm845 sm8150 sm8250 sm8350 \
	sm8450 sm8550 sm8650 sm8750 kaanapali sc8180x sc8280xp hamoa \
	glymur kodiak milos
POSTED_SOCS := maili hawi
POSTED_COMMIT_maili := 87f52ce022d04198695a44d061ba2cec3b984260
POSTED_COMMIT_hawi := 18a4ac4158ea2886b0558eec5c29877146e100bd
MAINLINE_DTBS := $(addprefix $(BUILD)/,$(addsuffix -mainline.dtb,$(MAINLINE_SOCS)))
POSTED_DTBS := $(if $(USB_POSTED_DTS),$(addprefix $(BUILD)/,$(addsuffix -posted.dtb,$(POSTED_SOCS))))
BOARD_DTBS := $(foreach pair,$(USB_BOARD_DTS),$(BUILD)/$(firstword $(subst =, ,$(pair)))-board.dtb)

CPPFLAGS := -E -P -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
	-I$(USB_DT_REFERENCE)/include \
	-I$(USB_DT_REFERENCE)/arch/arm64/boot/dts \
	-I$(USB_DT_REFERENCE)/arch/arm64/boot/dts/qcom \
	-I$(USB_DT_REFERENCE)/scripts/dtc/include-prefixes

.PHONY: all mainline posted clean
all: mainline $(BOARD_DTBS) $(POSTED_DTBS) \
	$(BUILD)/manifest.tsv $(BUILD)/provenance.tsv
mainline: $(MAINLINE_DTBS)
posted: $(POSTED_DTBS)

$(BUILD)/%-mainline.dtb: $(FIXTURE_DIR)/%-mainline.dts $(FIXTURE_DIR)/fixture-root.py
	@mkdir -p $(BUILD)
	@root=$$(python3 $(FIXTURE_DIR)/fixture-root.py $* $(USB_DT_REFERENCE)); \
	for choice in qcom/$*.dtsi "$$root"; do \
		test -n "$$choice" || continue; \
		$(CPP) -DUSB_DT_ROOT=\"$$choice\" -MD -MF $@.d $(CPPFLAGS) $< -o $@.pp || continue; \
		if $(DTC) -q -@ -I dts -O dtb -o $@ $@.pp 2>$@.log; then \
			printf '%s\n' "$$choice" >$@.source; \
			exit 0; \
		fi; \
	done; \
	echo "no complete DT root for $*" >&2; exit 1

$(BUILD)/%-board.dtb: $(FIXTURE_DIR)/%-mainline.dts
	@mkdir -p $(BUILD)
	@src=$$(for pair in $(USB_BOARD_DTS); do \
		case $$pair in $*=*) printf '%s\n' "$${pair#*=}"; break;; esac; \
	done); \
	test -n "$$src" || { echo "no board DT for $*" >&2; exit 1; }; \
	$(CPP) -DUSB_DT_ROOT=\"$$src\" -MD -MF $@.d $(CPPFLAGS) $< -o $@.pp
	$(DTC) -q -@ -I dts -O dtb -o $@ $@.pp 2>$@.log
	@src=$$(for pair in $(USB_BOARD_DTS); do \
		case $$pair in $*=*) printf '%s\n' "$${pair#*=}"; break;; esac; \
	done); printf '%s\n' "$$src" >$@.source

$(BUILD)/%-posted.pp: $(FIXTURE_DIR)/%-posted.dts
	@test -n "$(USB_POSTED_DTS)" || { echo "USB_POSTED_DTS is required" >&2; exit 1; }
	@mkdir -p $(BUILD)
	$(CPP) -DUSB_DT_ROOT=\"$*-posted-root.dts\" \
		-I$(USB_POSTED_DTS)/include -I$(USB_POSTED_DTS)/arch/arm64/boot/dts/qcom \
		-MD -MF $@.d $(CPPFLAGS) $< -o $@

$(BUILD)/%-posted.dtb: $(BUILD)/%-posted.pp
	$(DTC) -@ -I dts -O dtb -o $@ $<
	printf '%s\n%s\n' "$(USB_POSTED_DTS)/arch/arm64/boot/dts/qcom/$*-posted-root.dts" \
		"$(POSTED_COMMIT_$*)" >$@.source

$(BUILD)/manifest.tsv: $(FIXTURE_DIR)/manifest.tsv $(POSTED_DTBS)
	@mkdir -p $(BUILD)
	@if [ -n "$(POSTED_DTBS)" ]; then \
		cp $< $@; \
	else \
		awk -F '\t' '$$NF != "posted"' $< >$@; \
	fi

$(BUILD)/provenance.tsv: $(MAINLINE_DTBS) $(BOARD_DTBS) $(POSTED_DTBS) $(FIXTURE_DIR)/manifest.tsv
	@mkdir -p $(BUILD)
	@{ \
		printf 'file\tsource\tcommit\tinput_sha256\toutput_sha256\n'; \
		for file in $(MAINLINE_DTBS) $(BOARD_DTBS) $(POSTED_DTBS); do \
			source=$$(sed -n 1p $$file.source 2>/dev/null); \
			commit=$$(sed -n 2p $$file.source 2>/dev/null); \
			test -n "$$commit" || commit=$$(git -C $(USB_DT_REFERENCE) rev-parse HEAD); \
			case "$$source" in \
			/*) input=$$source;; \
			*) input=$(USB_DT_REFERENCE)/arch/arm64/boot/dts/$$source;; \
			esac; \
			printf '%s\t%s\t%s\t%s\t%s\n' "$$(basename $$file)" "$$source" "$$commit" \
				"$$(sha256sum $$input | cut -d' ' -f1)" \
				"$$(sha256sum $$file | cut -d' ' -f1)"; \
		done; \
	} >$@

clean:
	@echo "fixture outputs are build artifacts under $(BUILD)"
