target-user-calculator-core += $(O)/user/calculator/model.c.o
target-user-calculator-core += $(O)/user/calculator/layout.c.o
target-user-calculator-core += $(O)/user/calculator/render.c.o
target-user-calculator-core += $(O)/user/calculator/input.c.o
target-user-calculator-core += $(O)/user/calculator/application.c.o
target-user-calculator-core += $(O)/user/calculator/accessibility.c.o

target-user-calculator += $(O)/user/calculator/main.c.o
target-user-calculator += $(target-user-calculator-core)
target-user-calculator += $(O)/user/gui/builtin.a

$(O)/user/calculator.elf: $(target-user-calculator)
target-user += $(O)/user/calculator.stripped.elf

target-user-calculator-selftest += $(O)/user/calculator/tests/selftest.c.o
target-user-calculator-selftest += $(target-user-calculator-core)
target-user-calculator-selftest += $(O)/user/gui/builtin.a

$(O)/user/calculator-selftest.elf: $(target-user-calculator-selftest)

calculator-selftest: $(O)/user/calculator-selftest.elf
.PHONY: calculator-selftest
