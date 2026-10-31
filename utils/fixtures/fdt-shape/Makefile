fdt-shape-dir := $(O)/utils/fixtures/fdt-shape
fdt-shape-dtbs := $(addprefix $(fdt-shape-dir)/,small.dtb medium.dtb large.dtb)

$(fdt-shape-dir)/%.dts: $(TOPDIR)/utils/fixtures/fdt-shape/generate.py
	@mkdir -p $(@D)
	@python3 $< $@ --profile $*

$(fdt-shape-dir)/%.dtb: $(fdt-shape-dir)/%.dts
	@dtc -q -I dts -O dtb -o $@ $<

.PHONY: fdt-shape-fixtures
fdt-shape-fixtures: $(fdt-shape-dtbs)
