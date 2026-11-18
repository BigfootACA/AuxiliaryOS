#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the production EFI selector against independent engine contracts."""

import os
import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class EnginePolicy(unittest.TestCase):
    def test_retained_engine_binding(self):
        output = pathlib.Path(os.environ["O"])
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="efi-binding-", dir=output) as directory:
            binary = pathlib.Path(directory) / "test"
            subprocess.run([
                "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                str(ROOT / "utils/test-efi-el1-binding.c"), "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True)

    def test_service_contract(self):
        output = pathlib.Path(os.environ["O"])
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="efi-engine-", dir=output) as directory:
            work = pathlib.Path(directory)
            for name in ("kernel/firmware/efi-domain.h", "kernel/task/context.h",
                         "kernel/virt/engine.h", "kernel/soc/cpu.h"):
                target = work / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text('#include "fixture.h"\n')
            (work / "fixture.h").write_text(r'''
#ifndef FIXTURE_H
#define FIXTURE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef enum { EFI_EXECUTION_AUTO, EFI_EXECUTION_EL0, EFI_EXECUTION_EL1,
    EFI_EXECUTION_NATIVE } efi_execution_level;
typedef enum { EFI_HANDOFF_KEXEC, EFI_HANDOFF_VM } efi_handoff_mode;
typedef enum { VIRT_ENGINE_AUTO, VIRT_ENGINE_ARM64_NVHE,
    VIRT_ENGINE_ARM64_VHE, VIRT_ENGINE_GUNYAH_DOWNSTREAM,
    VIRT_ENGINE_GUNYAH_UPSTREAM } virt_engine_kind;
typedef struct { int unused; } cpu_context;
typedef struct { int status; } cpu;
#define CPU_RUNNING 1
extern cpu *cpus_virt_map[2];
#define VIRT_ARCH_ARM64 1
#define VIRT_RUN_BOUNDED 0
#define VIRT_RUN_PROXY 1
#define VIRT_CAP_STATE 1U
#define VIRT_ENGINE_BOUNDED_RUN (1U << 0)
#define VIRT_ENGINE_SHARED_TRANSLATION (1U << 1)
#define VIRT_ENGINE_REPLACE_MEMORY (1U << 2)
#define VIRT_ENGINE_FP_STATE (1U << 3)
#define VIRT_ENGINE_INVALIDATE_MEMORY (1U << 4)
#define VIRT_ENGINE_HVC_EXIT (1U << 19)
#define VIRT_ENGINE_CPU_IRQ_LINES (1U << 5)
typedef struct { uint8_t bytes[0x450]; } arm64_native_state;
typedef struct {
    unsigned architecture, features, capabilities, run_model, max_budget_us;
    size_t state_size;
    virt_engine_kind kind;
} virt_engine_info;
extern int virt_engine_query(virt_engine_kind kind, virt_engine_info *info);
#endif
''')
            arch = work / "arch/arm64/native-virt.h"
            arch.parent.mkdir(parents=True)
            arch.write_text('#include "fixture.h"\n')
            (work / "test.c").write_text(r'''
#include "fixture.h"
#include <errno.h>
#include <stdio.h>
cpu *cpus_virt_map[2];
static virt_engine_info contract;
int virt_engine_query(virt_engine_kind kind, virt_engine_info *info) {
    (void)kind;
    *info = contract;
    return 0;
}
extern int efi_execution_select_level(efi_execution_level, efi_execution_level *, virt_engine_kind *);
extern int efi_execution_select_handoff(efi_execution_level, efi_handoff_mode,
    efi_execution_level *, virt_engine_kind *);
static unsigned failed;
static void reject(const char *name) {
    efi_execution_level selected;
    virt_engine_kind engine;
    if (efi_execution_select_level(EFI_EXECUTION_EL1, &selected, &engine) != ENOTSUP) {
        fprintf(stderr, "FAIL: explicit EL1 accepts %s\n", name);
        failed++;
    }
    if (efi_execution_select_level(EFI_EXECUTION_AUTO, &selected, &engine) ||
        selected != EFI_EXECUTION_EL0) {
        fprintf(stderr, "FAIL: AUTO accepts %s\n", name);
        failed++;
    }
}
int main(void) {
    const virt_engine_info valid = {
        .kind = VIRT_ENGINE_ARM64_NVHE, .architecture = VIRT_ARCH_ARM64,
        .features = 0x1f | VIRT_ENGINE_HVC_EXIT, .capabilities = VIRT_CAP_STATE,
        .run_model = VIRT_RUN_BOUNDED, .max_budget_us = 10000,
        .state_size = sizeof(arm64_native_state),
    };
    efi_execution_level selected;
    virt_engine_kind engine;
    contract = valid;
    if (efi_execution_select_level(EFI_EXECUTION_EL1, &selected, &engine) ||
        selected != EFI_EXECUTION_EL1 || engine != valid.kind) return 2;
    contract.kind = VIRT_ENGINE_ARM64_VHE;
    if (efi_execution_select_level(EFI_EXECUTION_AUTO, &selected, &engine) ||
        selected != EFI_EXECUTION_EL1 || engine != contract.kind) return 2;
    contract = valid;
    contract.features &= ~VIRT_ENGINE_HVC_EXIT;
    reject("an engine without HVC exit routing");
    contract = valid; contract.state_size--;
    reject("an incompatible ARM64 register ABI");
    contract = valid; contract.capabilities = 0;
    reject("an engine without register access");
    contract = valid; contract.run_model = VIRT_RUN_PROXY;
    reject("a proxy run model");
    contract = valid; contract.max_budget_us = 0;
    reject("an engine without a preemption budget");
    for (unsigned bit = 0; bit < 5; bit++) {
        contract = valid; contract.features &= ~(1U << bit);
        reject("an incomplete isolation/state contract");
    }
    contract = valid; contract.architecture = 0;
    reject("a foreign architecture");
    if (efi_execution_select_level(EFI_EXECUTION_EL0, &selected, &engine) ||
        selected != EFI_EXECUTION_EL0 || engine != VIRT_ENGINE_AUTO) return 3;
    contract = valid;
    contract.features |= VIRT_ENGINE_CPU_IRQ_LINES;
    for (unsigned kind = VIRT_ENGINE_ARM64_NVHE; kind <= VIRT_ENGINE_ARM64_VHE; kind++) {
        contract.kind = kind;
        if (efi_execution_select_handoff(EFI_EXECUTION_AUTO, EFI_HANDOFF_VM,
                &selected, &engine) || selected != EFI_EXECUTION_EL1 || engine != kind) return 4;
    }
    if (efi_execution_select_handoff(EFI_EXECUTION_EL0, EFI_HANDOFF_VM,
            &selected, &engine) != ENOTSUP) return 5;
    if (efi_execution_select_handoff(EFI_EXECUTION_NATIVE, EFI_HANDOFF_VM,
            &selected, &engine) != ENOTSUP) return 6;
    contract.features &= ~VIRT_ENGINE_CPU_IRQ_LINES;
    if (efi_execution_select_handoff(EFI_EXECUTION_AUTO, EFI_HANDOFF_VM,
            &selected, &engine) != ENOTSUP) return 7;
    contract = (virt_engine_info){0};
    if (efi_execution_select_handoff(EFI_EXECUTION_AUTO, EFI_HANDOFF_VM,
            &selected, &engine) != ENOTSUP) return 8;
    if (efi_execution_select_handoff(EFI_EXECUTION_AUTO, EFI_HANDOFF_KEXEC,
            &selected, &engine) || selected != EFI_EXECUTION_EL0) return 9;
    if (efi_execution_select_handoff(EFI_EXECUTION_AUTO, 99,
            &selected, &engine) != EINVAL) return 10;
    return failed ? 1 : 0;
}
''')
            binary = work / "test"
            subprocess.run([
                "cc", "-std=gnu11", "-D__aarch64__", "-Wall", "-Wextra",
                "-Werror", "-I", str(work),
                str(ROOT / "kernel/uefi/execution/virtual.c"),
                str(work / "test.c"), "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
