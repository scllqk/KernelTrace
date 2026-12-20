#ifndef KTRACE_USER_RESOLVE_H
#define KTRACE_USER_RESOLVE_H

#include <abi.h>
#include <stddef.h>
#include <stdint.h>

struct kt_mem_elf_info {
	uint64_t base;
	uint64_t sym_va;
	uint32_t range_count;
	struct ktrace_va_range ranges[KTRACE_MAX_RANGES];
};

struct kt_elf_info {
	char match_name[KTRACE_MAX_MATCH_NAME];
	uint64_t trigger_file_off;
	uint64_t trigger_seg_vaddr;
	uint32_t range_count;
	struct ktrace_va_range rel_ranges[KTRACE_MAX_RANGES];
};

int kt_valid_pkg_name(const char *pkg);
int kt_resolve_pkg_uid(const char *pkg, uint32_t *uid_out);
int kt_resolve_pkg_so(const char *pkg, const char *so_name,
	uint64_t page_size, struct kt_elf_info *out);
int kt_resolve_file_so(const char *path, const char *so_name,
	uint64_t page_size, struct kt_elf_info *out);
int kt_resolve_file_so_symbol(const char *path, const char *so_name,
	uint64_t page_size, const char *sym_name, struct kt_elf_info *out,
	uint64_t *sym_va_out);
int kt_resolve_pkg_so_symbol(const char *pkg, const char *so_name,
	uint64_t page_size, const char *sym_name, struct kt_elf_info *out,
	uint64_t *sym_va_out);
int kt_find_so_path(const char *so_name, char *out, size_t out_size);
int kt_resolve_mem_elf_symbol(int32_t pid, uint64_t base_va, const char *sym_name,
	struct kt_mem_elf_info *out);
int kt_resolve_pid_so_symbol(int32_t pid, const char *so_name,
	const char *sym_name, uint64_t *sym_va_out);
int kt_launch_pkg(const char *pkg);
int kt_launch_pkg_activity(const char *pkg, const char *activity, uint32_t retries);
int kt_force_stop_pkg(const char *pkg);

#endif
