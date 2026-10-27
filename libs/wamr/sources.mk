# SPDX-License-Identifier: LGPL-3.0-or-later
# WAMR f5324c182fae0a6eaa14aa23ec886f0ba40d40e1; interpreter core only.
wamr-core := upstream/core
wamr-sources := platform.c slice.c \
	$(addprefix $(wamr-core)/iwasm/common/,wasm_c_api.c wasm_exec_env.c wasm_loader_common.c \
		wasm_memory.c wasm_native.c wasm_runtime_common.c) \
	$(addprefix $(wamr-core)/iwasm/interpreter/,wasm_loader.c wasm_runtime.c wasm_interp_fast.c) \
	$(wamr-core)/iwasm/libraries/thread-mgr/thread_manager.c \
	$(wamr-core)/shared/mem-alloc/mem_alloc.c \
	$(addprefix $(wamr-core)/shared/mem-alloc/ems/,ems_alloc.c ems_gc.c ems_hmu.c ems_kfc.c) \
	$(addprefix $(wamr-core)/shared/utils/,bh_assert.c bh_bitmap.c bh_common.c bh_hashmap.c \
		bh_leb128.c bh_list.c bh_log.c bh_vector.c)
wamr-includes := . $(wamr-core)/iwasm/include $(wamr-core)/iwasm/common \
	$(wamr-core)/iwasm/interpreter $(wamr-core)/shared/utils \
	$(wamr-core)/iwasm/libraries/thread-mgr \
	$(wamr-core)/shared/mem-alloc $(wamr-core)/shared/platform/include
