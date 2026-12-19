#include "fpsimd.h"

#include <asm/current.h>
#include <asm/thread_info.h>
#include <linux/string.h>
#include <log.h>

#include "kapi/kapi.h"

static struct ktrace_vec128 g_fpsimd_probe[KTRACE_VREG_COUNT]
	__attribute__((aligned(16)));
static struct ktrace_vec128 g_fpsimd_saved[KTRACE_VREG_COUNT]
	__attribute__((aligned(16)));

static void fpsimd_write_live(const struct ktrace_vec128 *src) {
	asm volatile(
		".arch_extension fp\n\t"
		"ldp q0, q1, [%0, #0]\n\t"
		"ldp q2, q3, [%0, #32]\n\t"
		"ldp q4, q5, [%0, #64]\n\t"
		"ldp q6, q7, [%0, #96]\n\t"
		"ldp q8, q9, [%0, #128]\n\t"
		"ldp q10, q11, [%0, #160]\n\t"
		"ldp q12, q13, [%0, #192]\n\t"
		"ldp q14, q15, [%0, #224]\n\t"
		"ldp q16, q17, [%0, #256]\n\t"
		"ldp q18, q19, [%0, #288]\n\t"
		"ldp q20, q21, [%0, #320]\n\t"
		"ldp q22, q23, [%0, #352]\n\t"
		"ldp q24, q25, [%0, #384]\n\t"
		"ldp q26, q27, [%0, #416]\n\t"
		"ldp q28, q29, [%0, #448]\n\t"
		"ldp q30, q31, [%0, #480]\n\t"
		".arch_extension nofp\n\t"
		:: "r"(src) : "memory");
}

static void fpsimd_read_live(struct ktrace_vec128 *dst) {
	asm volatile(
		".arch_extension fp\n\t"
		"stp q0, q1, [%0, #0]\n\t"
		"stp q2, q3, [%0, #32]\n\t"
		"stp q4, q5, [%0, #64]\n\t"
		"stp q6, q7, [%0, #96]\n\t"
		"stp q8, q9, [%0, #128]\n\t"
		"stp q10, q11, [%0, #160]\n\t"
		"stp q12, q13, [%0, #192]\n\t"
		"stp q14, q15, [%0, #224]\n\t"
		"stp q16, q17, [%0, #256]\n\t"
		"stp q18, q19, [%0, #288]\n\t"
		"stp q20, q21, [%0, #320]\n\t"
		"stp q22, q23, [%0, #352]\n\t"
		"stp q24, q25, [%0, #384]\n\t"
		"stp q26, q27, [%0, #416]\n\t"
		"stp q28, q29, [%0, #448]\n\t"
		"stp q30, q31, [%0, #480]\n\t"
		".arch_extension nofp\n\t"
		:: "r"(dst) : "memory");
}

static uint64_t read_cpacr_el1(void) {
	uint64_t val;

	asm volatile("mrs %0, cpacr_el1" : "=r"(val));
	return val;
}

int fpsimd_capture_current(const struct task_struct *task,
	struct ktrace_vector_state *out) {
	const struct kt_kapi_ctx *kapi = kapi_get();
	const uint8_t *ti = (const uint8_t *)current_thread_info();
	uint64_t ti_flags;
	uint64_t cpacr;

	if (!out || !kapi || !ti)
		return 0;

	ti_flags = *(const uint64_t *)(ti + kapi->ti_flags_offset);
	cpacr = read_cpacr_el1();
	out->reserved = 0;

	if (!(ti_flags & _TIF_FOREIGN_FPSTATE) &&
	    (cpacr & KT_CPACR_FPEN_MASK) == KT_CPACR_FPEN_EL0_EL1) {
		fpsimd_read_live(out->q);
		out->valid_mask = KT_VEC_VALID_ALL;
		return 1;
	}

	if (task && !(ti_flags & _TIF_SVE) && kapi->fpsimd_offset >= 0) {
		memcpy(out->q, (const uint8_t *)task + kapi->fpsimd_offset, sizeof(out->q));
		out->valid_mask = KT_VEC_VALID_ALL;
		return 1;
	}

	out->valid_mask = 0;
	return 0;
}

void fpsimd_resolve_offset(struct kt_kapi_ctx *kapi) {
	const uint8_t *task = (const uint8_t *)current;
	const uint8_t *ti = (const uint8_t *)current_thread_info();
	uint32_t i;
	uint32_t off;
	uint32_t matches = 0;
	uint32_t found = 0;
	uint64_t flags;
	uint64_t ti_flags;
	uint64_t cpacr;

	if (!kapi || !task || !ti)
		return;
	if (kapi->fpsimd_offset >= 0)
		return;
	if (!kapi->syms.fpsimd_restore_current_state || !kapi->syms.fpsimd_save)
		return;

	cpacr = read_cpacr_el1();
	if ((cpacr & KT_CPACR_FPEN_MASK) != KT_CPACR_FPEN_EL0_EL1)
		return;

	kapi->syms.fpsimd_restore_current_state();

	for (i = 0; i < KTRACE_VREG_COUNT; i++) {
		g_fpsimd_probe[i].lo =
			(uint64_t)(i + 1u) * 0x9e3779b97f4a7c15ULL ^
			0x243f6a8885a308d3ULL;
		g_fpsimd_probe[i].hi =
			(uint64_t)(i + 1u) * 0x13198a2e03707344ULL ^
			0xa4093822299f31d0ULL;
	}

	flags = kapi_irq_save();
	ti_flags = *(const uint64_t *)(ti + kapi->ti_flags_offset);
	if (!(ti_flags & (_TIF_FOREIGN_FPSTATE | _TIF_SVE))) {
		fpsimd_read_live(g_fpsimd_saved);
		fpsimd_write_live(g_fpsimd_probe);
		kapi->syms.fpsimd_save();
		fpsimd_write_live(g_fpsimd_saved);
		for (off = 0;
		     off + sizeof(g_fpsimd_probe) <= KT_TASK_SCAN_LIMIT;
		     off += 8u) {
			if (memcmp(task + off, g_fpsimd_probe,
				   sizeof(g_fpsimd_probe)) == 0) {
				matches++;
				if (matches == 1u)
					found = off;
			}
		}
		if (matches == 1u) {
			memcpy((uint8_t *)current + found, g_fpsimd_saved,
				sizeof(g_fpsimd_saved));
			kapi->fpsimd_offset = (int32_t)found;
		}
	}
	kapi_irq_restore(flags);

	logi("fpsimd probe matches=%u offset=%d\n", matches,
		matches == 1u ? (int32_t)found : -1);
}
