#ifndef KTRACE_OPTIONS_H
#define KTRACE_OPTIONS_H

#include <abi.h>
#include <stdint.h>

#define KT_MAX_CUSTOM_SNAPS 16u
#define KT_SNAP_CAP_MIN 64u
#define KT_SNAP_CAP_MAX 65536u

struct kt_ptr_spec {
	uint8_t reg;
	uint8_t flags;
	uint8_t depth;
	uint8_t widths;
	int32_t add;
	int32_t steps[KTRACE_PTR_MAX_DEPTH];
};

struct kt_snap_spec {
	char lib_name[64];
	char sym_name[128];
	uint32_t max_bytes;
	uint8_t when;
	uint8_t len_reg;
	uint8_t mul_reg;
	uint8_t pad;
	uint32_t len_flags;
	struct kt_ptr_spec ptr;
};

struct kt_dump_spec {
	uint32_t max_bytes;
	uint8_t len_reg;
	uint8_t mul_reg;
	uint8_t pad[2];
	uint32_t len_flags;
	struct kt_ptr_spec ptr;
};

struct kt_cond_spec {
	uint64_t value;
	uint64_t addr;
	uint8_t kind;
	uint8_t op;
	uint8_t reg;
	uint8_t flags;
};

struct kt_bp_spec {
	uint64_t value;
	uint32_t flags;
};

struct kt_watch_spec {
	uint64_t va;
	uint32_t len;
	uint32_t type;
};

struct kt_alt_spec {
	uint64_t value;
	const char *sym;
	uint8_t kind;
	uint8_t pad[7];
};

struct kt_options {
	const char *pkg;
	const char *so_name;
	const char *so_path;
	const char *entry_sym;
	const char *out_path;
	const char *launch_activity;
	int32_t pid;
	uint32_t uid;
	uint32_t flags;
	uint32_t buf_mb;
	uint32_t shard_mb;
	uint32_t gzip_level;
	int gzip;
	uint32_t loop_limit;
	uint32_t max_calls;
	uint32_t snap_cap;
	uint64_t duration_ms;
	uint64_t max_steps;
	uint64_t entry;
	uint64_t mem_elf;
	int has_mem_elf;
	int absolute;
	int has_entry;
	int auto_launch;
	int include_syms;
	int pin_big;
	uint32_t watch_dump_bytes;
	uint32_t cond_max_hits;
	uint32_t launch_retries;
	int watch_dump_set;
	uint32_t extra_count;
	struct ktrace_va_range extra_ranges[KTRACE_MAX_RANGES];
	uint32_t snap_spec_count;
	struct kt_snap_spec snap_specs[KT_MAX_CUSTOM_SNAPS];
	uint32_t dump_count;
	struct kt_dump_spec dump_specs[KTRACE_MAX_DUMP_RULES];
	uint32_t cond_count;
	struct kt_cond_spec cond_specs[KTRACE_MAX_COND_RULES];
	uint32_t watch_count;
	struct kt_watch_spec watch_specs[KTRACE_MAX_WATCH_RULES];
	uint32_t bp_count;
	struct kt_bp_spec bp_specs[KTRACE_MAX_BREAKPOINTS];
	uint32_t alt_entry_count;
	struct kt_alt_spec alt_entries[KTRACE_MAX_ALT_ENTRIES];
};

void kt_print_usage(const char *prog);
int kt_parse_options(int argc, char **argv, struct kt_options *o);

#endif
