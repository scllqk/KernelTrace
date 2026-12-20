#include "hwbp.h"

#include <abi.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <log.h>

#include "kapi/kapi.h"

static uint32_t g_brp_total;
static uint32_t g_usable_slots;
static uint32_t g_slot_reg[KT_HWBP_SLOT_MAX];
static uint32_t g_cpu_armed_mask[KT_MAX_CPU_MAP];
static uint32_t g_wrp_total;
static uint32_t g_wp_slots;
static uint32_t g_wp_reg[KT_HWBP_WP_MAX];
static uint32_t g_cpu_wp_mask[KT_MAX_CPU_MAP];

static void write_dbgwvr(uint32_t idx, uint64_t val) {
	switch (idx) {
	case 0:  asm volatile("msr dbgwvr0_el1, %0" :: "r"(val)); break;
	case 1:  asm volatile("msr dbgwvr1_el1, %0" :: "r"(val)); break;
	case 2:  asm volatile("msr dbgwvr2_el1, %0" :: "r"(val)); break;
	case 3:  asm volatile("msr dbgwvr3_el1, %0" :: "r"(val)); break;
	case 4:  asm volatile("msr dbgwvr4_el1, %0" :: "r"(val)); break;
	case 5:  asm volatile("msr dbgwvr5_el1, %0" :: "r"(val)); break;
	case 6:  asm volatile("msr dbgwvr6_el1, %0" :: "r"(val)); break;
	case 7:  asm volatile("msr dbgwvr7_el1, %0" :: "r"(val)); break;
	case 8:  asm volatile("msr dbgwvr8_el1, %0" :: "r"(val)); break;
	case 9:  asm volatile("msr dbgwvr9_el1, %0" :: "r"(val)); break;
	case 10: asm volatile("msr dbgwvr10_el1, %0" :: "r"(val)); break;
	case 11: asm volatile("msr dbgwvr11_el1, %0" :: "r"(val)); break;
	case 12: asm volatile("msr dbgwvr12_el1, %0" :: "r"(val)); break;
	case 13: asm volatile("msr dbgwvr13_el1, %0" :: "r"(val)); break;
	case 14: asm volatile("msr dbgwvr14_el1, %0" :: "r"(val)); break;
	case 15: asm volatile("msr dbgwvr15_el1, %0" :: "r"(val)); break;
	default: break;
	}
}

static void write_dbgwcr(uint32_t idx, uint64_t val) {
	switch (idx) {
	case 0:  asm volatile("msr dbgwcr0_el1, %0" :: "r"(val)); break;
	case 1:  asm volatile("msr dbgwcr1_el1, %0" :: "r"(val)); break;
	case 2:  asm volatile("msr dbgwcr2_el1, %0" :: "r"(val)); break;
	case 3:  asm volatile("msr dbgwcr3_el1, %0" :: "r"(val)); break;
	case 4:  asm volatile("msr dbgwcr4_el1, %0" :: "r"(val)); break;
	case 5:  asm volatile("msr dbgwcr5_el1, %0" :: "r"(val)); break;
	case 6:  asm volatile("msr dbgwcr6_el1, %0" :: "r"(val)); break;
	case 7:  asm volatile("msr dbgwcr7_el1, %0" :: "r"(val)); break;
	case 8:  asm volatile("msr dbgwcr8_el1, %0" :: "r"(val)); break;
	case 9:  asm volatile("msr dbgwcr9_el1, %0" :: "r"(val)); break;
	case 10: asm volatile("msr dbgwcr10_el1, %0" :: "r"(val)); break;
	case 11: asm volatile("msr dbgwcr11_el1, %0" :: "r"(val)); break;
	case 12: asm volatile("msr dbgwcr12_el1, %0" :: "r"(val)); break;
	case 13: asm volatile("msr dbgwcr13_el1, %0" :: "r"(val)); break;
	case 14: asm volatile("msr dbgwcr14_el1, %0" :: "r"(val)); break;
	case 15: asm volatile("msr dbgwcr15_el1, %0" :: "r"(val)); break;
	default: break;
	}
}

static void write_dbgbvr(uint32_t idx, uint64_t val) {
	switch (idx) {
	case 0:  asm volatile("msr dbgbvr0_el1, %0" :: "r"(val)); break;
	case 1:  asm volatile("msr dbgbvr1_el1, %0" :: "r"(val)); break;
	case 2:  asm volatile("msr dbgbvr2_el1, %0" :: "r"(val)); break;
	case 3:  asm volatile("msr dbgbvr3_el1, %0" :: "r"(val)); break;
	case 4:  asm volatile("msr dbgbvr4_el1, %0" :: "r"(val)); break;
	case 5:  asm volatile("msr dbgbvr5_el1, %0" :: "r"(val)); break;
	case 6:  asm volatile("msr dbgbvr6_el1, %0" :: "r"(val)); break;
	case 7:  asm volatile("msr dbgbvr7_el1, %0" :: "r"(val)); break;
	case 8:  asm volatile("msr dbgbvr8_el1, %0" :: "r"(val)); break;
	case 9:  asm volatile("msr dbgbvr9_el1, %0" :: "r"(val)); break;
	case 10: asm volatile("msr dbgbvr10_el1, %0" :: "r"(val)); break;
	case 11: asm volatile("msr dbgbvr11_el1, %0" :: "r"(val)); break;
	case 12: asm volatile("msr dbgbvr12_el1, %0" :: "r"(val)); break;
	case 13: asm volatile("msr dbgbvr13_el1, %0" :: "r"(val)); break;
	case 14: asm volatile("msr dbgbvr14_el1, %0" :: "r"(val)); break;
	case 15: asm volatile("msr dbgbvr15_el1, %0" :: "r"(val)); break;
	default: break;
	}
}

static void write_dbgbcr(uint32_t idx, uint64_t val) {
	switch (idx) {
	case 0:  asm volatile("msr dbgbcr0_el1, %0" :: "r"(val)); break;
	case 1:  asm volatile("msr dbgbcr1_el1, %0" :: "r"(val)); break;
	case 2:  asm volatile("msr dbgbcr2_el1, %0" :: "r"(val)); break;
	case 3:  asm volatile("msr dbgbcr3_el1, %0" :: "r"(val)); break;
	case 4:  asm volatile("msr dbgbcr4_el1, %0" :: "r"(val)); break;
	case 5:  asm volatile("msr dbgbcr5_el1, %0" :: "r"(val)); break;
	case 6:  asm volatile("msr dbgbcr6_el1, %0" :: "r"(val)); break;
	case 7:  asm volatile("msr dbgbcr7_el1, %0" :: "r"(val)); break;
	case 8:  asm volatile("msr dbgbcr8_el1, %0" :: "r"(val)); break;
	case 9:  asm volatile("msr dbgbcr9_el1, %0" :: "r"(val)); break;
	case 10: asm volatile("msr dbgbcr10_el1, %0" :: "r"(val)); break;
	case 11: asm volatile("msr dbgbcr11_el1, %0" :: "r"(val)); break;
	case 12: asm volatile("msr dbgbcr12_el1, %0" :: "r"(val)); break;
	case 13: asm volatile("msr dbgbcr13_el1, %0" :: "r"(val)); break;
	case 14: asm volatile("msr dbgbcr14_el1, %0" :: "r"(val)); break;
	case 15: asm volatile("msr dbgbcr15_el1, %0" :: "r"(val)); break;
	default: break;
	}
}

static void ensure_mdscr_mde(void) {
	uint64_t mdscr;

	asm volatile("mrs %0, mdscr_el1" : "=r"(mdscr));
	if (!(mdscr & KT_MDSCR_MDE)) {
		mdscr |= KT_MDSCR_MDE;
		asm volatile("msr mdscr_el1, %0" :: "r"(mdscr));
	}
}

int hwbp_init(void) {
	uint64_t dfr0;
	uint32_t i;

	memset(g_cpu_armed_mask, 0, sizeof(g_cpu_armed_mask));
	memset(g_cpu_wp_mask, 0, sizeof(g_cpu_wp_mask));
	asm volatile("mrs %0, id_aa64dfr0_el1" : "=r"(dfr0));
	g_brp_total = (uint32_t)(((dfr0 >> 12) & 0xfULL) + 1ULL);
	if (g_brp_total < 2u || g_brp_total > 16u) {
		loge("unsupported hardware BRP count=%u\n", g_brp_total);
		return -ENODEV;
	}
	g_wrp_total = (uint32_t)(((dfr0 >> 20) & 0xfULL) + 1ULL);
	if (g_wrp_total > 16u) {
		loge("unsupported hardware WRP count=%u\n", g_wrp_total);
		return -ENODEV;
	}

	g_usable_slots = g_brp_total >= KT_HWBP_SLOT_MAX ? KT_HWBP_SLOT_MAX : g_brp_total;
	for (i = 0; i < g_usable_slots; i++)
		g_slot_reg[i] = g_brp_total - g_usable_slots + i;
	g_wp_slots = g_wrp_total >= KT_HWBP_WP_MAX ? KT_HWBP_WP_MAX : g_wrp_total;
	for (i = 0; i < g_wp_slots; i++)
		g_wp_reg[i] = g_wrp_total - g_wp_slots + i;

	logi("hwbp ready total_brps=%u slots=%u base_reg=%u wrp_total=%u wp_slots=%u wp_base=%u\n",
		g_brp_total, g_usable_slots, g_slot_reg[0], g_wrp_total, g_wp_slots, g_wp_reg[0]);
	return 0;
}

static void clear_all_cpu_cb(void *info) {
	(void)info;
	hwbp_clear_all_current();
}

void hwbp_exit(void) {
	hwbp_clear_all_cpus();
}

uint32_t hwbp_brp_slots(void) {
	return g_usable_slots;
}

uint32_t hwbp_watch_slots(void) {
	return g_wp_slots;
}

int hwbp_set_current(enum kt_hwbp_slot slot, uint64_t va) {
	uint64_t flags;
	uint16_t cpu;
	uint32_t reg_idx;

	if ((uint32_t)slot >= g_usable_slots || !va)
		return -EINVAL;

	flags = kapi_irq_save();
	cpu = kapi_cpu_id();
	reg_idx = g_slot_reg[slot];

	write_dbgbcr(reg_idx, 0ULL);
	write_dbgbvr(reg_idx, va & ~3ULL);
	write_dbgbcr(reg_idx, KT_DBGBCR_EL0_EXEC);
	ensure_mdscr_mde();
	asm volatile("isb" ::: "memory");

	if (cpu < KT_MAX_CPU_MAP)
		g_cpu_armed_mask[cpu] |= (1u << (uint32_t)slot);
	kapi_irq_restore(flags);
	return 0;
}

void hwbp_clear_current(enum kt_hwbp_slot slot) {
	uint64_t flags;
	uint16_t cpu;
	uint32_t reg_idx;

	if ((uint32_t)slot >= g_usable_slots)
		return;

	flags = kapi_irq_save();
	cpu = kapi_cpu_id();
	reg_idx = g_slot_reg[slot];

	write_dbgbcr(reg_idx, 0ULL);
	write_dbgbvr(reg_idx, 0ULL);
	asm volatile("isb" ::: "memory");

	if (cpu < KT_MAX_CPU_MAP)
		g_cpu_armed_mask[cpu] &= ~(1u << (uint32_t)slot);
	kapi_irq_restore(flags);
}

void hwbp_clear_all_current(void) {
	uint64_t flags = kapi_irq_save();
	uint16_t cpu = kapi_cpu_id();
	uint32_t i;

	for (i = 0; i < g_usable_slots; i++) {
		write_dbgbcr(g_slot_reg[i], 0ULL);
		write_dbgbvr(g_slot_reg[i], 0ULL);
	}
	for (i = 0; i < g_wp_slots; i++) {
		write_dbgwcr(g_wp_reg[i], 0ULL);
		write_dbgwvr(g_wp_reg[i], 0ULL);
	}
	asm volatile("isb" ::: "memory");
	if (cpu < KT_MAX_CPU_MAP) {
		g_cpu_armed_mask[cpu] = 0u;
		g_cpu_wp_mask[cpu] = 0u;
	}
	kapi_irq_restore(flags);
}

void hwbp_clear_all_cpus(void) {
	kapi_on_each_cpu(clear_all_cpu_cb, 0);
}

void hwbp_clear_if_armed_current(void) {
	uint64_t flags = kapi_irq_save();
	uint16_t cpu = kapi_cpu_id();
	uint32_t mask;
	uint32_t wmask;
	uint32_t i;

	if (cpu >= KT_MAX_CPU_MAP)
		goto out;
	mask = g_cpu_armed_mask[cpu];
	wmask = g_cpu_wp_mask[cpu];
	if (!mask && !wmask)
		goto out;

	for (i = 0; i < g_usable_slots; i++) {
		if (mask & (1u << i)) {
			write_dbgbcr(g_slot_reg[i], 0ULL);
			write_dbgbvr(g_slot_reg[i], 0ULL);
		}
	}
	for (i = 0; i < g_wp_slots; i++) {
		if (wmask & (1u << i)) {
			write_dbgwcr(g_wp_reg[i], 0ULL);
			write_dbgwvr(g_wp_reg[i], 0ULL);
		}
	}
	asm volatile("isb" ::: "memory");
	g_cpu_armed_mask[cpu] = 0u;
	g_cpu_wp_mask[cpu] = 0u;
out:
	kapi_irq_restore(flags);
}

int hwbp_set_watch_current(uint32_t slot, uint64_t va, uint32_t len, uint32_t type) {
	uint64_t flags;
	uint64_t bas;
	uint64_t cr;
	uint32_t off;
	uint16_t cpu;
	uint32_t reg_idx;

	if (slot >= g_wp_slots || !va)
		return -EINVAL;
	if (len != 1u && len != 2u && len != 4u && len != 8u)
		return -EINVAL;
	if (type != KTRACE_WATCH_READ && type != KTRACE_WATCH_WRITE &&
	    type != KTRACE_WATCH_RW)
		return -EINVAL;
	off = (uint32_t)(va & 7ULL);
	if (len == 8u && off)
		return -EINVAL;
	if (off + len > 8u)
		return -EINVAL;

	bas = ((1ULL << len) - 1ULL) << off;
	cr = 1ULL | (2ULL << 1) | ((uint64_t)type << 3) | (bas << 5);
	flags = kapi_irq_save();
	cpu = kapi_cpu_id();
	reg_idx = g_wp_reg[slot];

	write_dbgwcr(reg_idx, 0ULL);
	write_dbgwvr(reg_idx, va & ~7ULL);
	write_dbgwcr(reg_idx, cr);
	ensure_mdscr_mde();
	asm volatile("isb" ::: "memory");

	if (cpu < KT_MAX_CPU_MAP)
		g_cpu_wp_mask[cpu] |= (1u << slot);
	kapi_irq_restore(flags);
	return 0;
}

void hwbp_clear_watch_current(uint32_t slot) {
	uint64_t flags;
	uint16_t cpu;
	uint32_t reg_idx;

	if (slot >= g_wp_slots)
		return;
	flags = kapi_irq_save();
	cpu = kapi_cpu_id();
	reg_idx = g_wp_reg[slot];
	write_dbgwcr(reg_idx, 0ULL);
	write_dbgwvr(reg_idx, 0ULL);
	asm volatile("isb" ::: "memory");
	if (cpu < KT_MAX_CPU_MAP)
		g_cpu_wp_mask[cpu] &= ~(1u << slot);
	kapi_irq_restore(flags);
}

void hwbp_clear_watch_all_current(void) {
	uint64_t flags = kapi_irq_save();
	uint16_t cpu = kapi_cpu_id();
	uint32_t i;

	for (i = 0; i < g_wp_slots; i++) {
		write_dbgwcr(g_wp_reg[i], 0ULL);
		write_dbgwvr(g_wp_reg[i], 0ULL);
	}
	asm volatile("isb" ::: "memory");
	if (cpu < KT_MAX_CPU_MAP)
		g_cpu_wp_mask[cpu] = 0u;
	kapi_irq_restore(flags);
}
