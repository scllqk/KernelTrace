#ifndef KTRACE_FPSIMD_H
#define KTRACE_FPSIMD_H

#include <abi.h>

#define KT_CPACR_FPEN_MASK (3ULL << 20)
#define KT_CPACR_FPEN_EL0_EL1 (3ULL << 20)
#define KT_VEC_VALID_ALL 0xffffffffu

struct task_struct;
struct kt_kapi_ctx;

int fpsimd_capture_current(const struct task_struct *task,
	struct ktrace_vector_state *out);
void fpsimd_resolve_offset(struct kt_kapi_ctx *kapi);

#endif
