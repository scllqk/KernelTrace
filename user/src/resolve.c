#include "resolve.h"
#include "io.h"

#include <ctype.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint16_t rd_u16(const uint8_t *p) {
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32(const uint8_t *p) {
	return (uint32_t)p[0] |
		((uint32_t)p[1] << 8) |
		((uint32_t)p[2] << 16) |
		((uint32_t)p[3] << 24);
}

static int read_at(FILE *fp, uint64_t off, void *buf, size_t len) {
	if (fseeko(fp, (off_t)off, SEEK_SET) != 0)
		return -EIO;
	if (fread(buf, 1, len, fp) != len)
		return -EIO;
	return 0;
}

int kt_valid_pkg_name(const char *pkg) {
	if (!pkg || !pkg[0] || strlen(pkg) > 200u)
		return 0;
	for (const char *p = pkg; *p; p++) {
		unsigned char c = (unsigned char)*p;
		if (!isalnum(c) && c != '.' && c != '_' && c != '-')
			return 0;
	}
	return 1;
}

int kt_resolve_pkg_uid(const char *pkg, uint32_t *uid_out) {
	FILE *fp;
	char line[512];

	if (!kt_valid_pkg_name(pkg) || !uid_out)
		return -EINVAL;

	fp = fopen("/data/system/packages.list", "r");
	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			char name[256];
			unsigned int uid = 0;
			if (sscanf(line, "%255s %u", name, &uid) == 2 &&
			    strcmp(name, pkg) == 0) {
				*uid_out = (uint32_t)uid;
				fclose(fp);
				return 0;
			}
		}
		fclose(fp);
	}

	char cmd[320];
	snprintf(cmd, sizeof(cmd), "pm list packages -U %s 2>/dev/null", pkg);
	fp = popen(cmd, "r");
	if (!fp)
		return -errno;

	int rc = -ENOENT;
	while (fgets(line, sizeof(line), fp)) {
		char name[256];
		unsigned int uid = 0;
		if (sscanf(line, "package:%255s uid:%u", name, &uid) == 2 &&
		    strcmp(name, pkg) == 0) {
			*uid_out = (uint32_t)uid;
			rc = 0;
			break;
		}
	}
	pclose(fp);
	return rc;
}

static int find_zip_stored_entry(FILE *fp, const char *entry_name,
	uint64_t *data_off_out) {
	if (fseeko(fp, 0, SEEK_END) != 0)
		return -EIO;
	off_t fsize = ftello(fp);
	if (fsize < 22)
		return -EINVAL;

	size_t tail_len = (size_t)(fsize > 65557 ? 65557 : fsize);
	uint8_t *tail = (uint8_t *)malloc(tail_len);
	if (!tail)
		return -ENOMEM;

	if (read_at(fp, (uint64_t)fsize - tail_len, tail, tail_len) != 0) {
		free(tail);
		return -EIO;
	}

	int64_t eocd_pos = -1;
	for (int64_t i = (int64_t)tail_len - 22; i >= 0; i--) {
		if (rd_u32(tail + i) == 0x06054b50u) {
			eocd_pos = i;
			break;
		}
	}
	if (eocd_pos < 0) {
		free(tail);
		return -ENOENT;
	}

	uint32_t cd_size = rd_u32(tail + eocd_pos + 12);
	uint32_t cd_off = rd_u32(tail + eocd_pos + 16);
	free(tail);

	if ((uint64_t)cd_off + cd_size > (uint64_t)fsize || cd_size > 32u * 1024u * 1024u)
		return -EINVAL;

	uint8_t *cd = (uint8_t *)malloc(cd_size);
	if (!cd)
		return -ENOMEM;
	if (read_at(fp, cd_off, cd, cd_size) != 0) {
		free(cd);
		return -EIO;
	}

	size_t target_len = strlen(entry_name);
	size_t pos = 0;
	int rc = -ENOENT;
	while (pos + 46 <= cd_size) {
		if (rd_u32(cd + pos) != 0x02014b50u)
			break;
		uint16_t method = rd_u16(cd + pos + 10);
		uint16_t name_len = rd_u16(cd + pos + 28);
		uint16_t extra_len = rd_u16(cd + pos + 30);
		uint16_t comment_len = rd_u16(cd + pos + 32);
		uint32_t local_off = rd_u32(cd + pos + 42);
		size_t next_pos = pos + 46u + name_len + extra_len + comment_len;
		if (next_pos > cd_size)
			break;

		if (name_len == target_len &&
		    memcmp(cd + pos + 46, entry_name, target_len) == 0) {
			if (method != 0) {
				rc = -ENOTSUP;
				break;
			}
			uint8_t lh[30];
			if (read_at(fp, local_off, lh, sizeof(lh)) == 0 &&
			    rd_u32(lh) == 0x04034b50u) {
				uint16_t lh_name_len = rd_u16(lh + 26);
				uint16_t lh_extra_len = rd_u16(lh + 28);
				*data_off_out = (uint64_t)local_off + 30ULL +
					lh_name_len + lh_extra_len;
				rc = 0;
			} else {
				rc = -EIO;
			}
			break;
		}
		pos = next_pos;
	}

	free(cd);
	return rc;
}

static int lookup_symbol_in_fp(FILE *fp, uint64_t base_off, const char *sym_name,
	uint64_t *out_va) {
	Elf64_Ehdr eh;
	Elf64_Shdr *secs = NULL;
	uint64_t fallback = 0;
	int have_fallback = 0;
	int rc = -ENOENT;

	if (!fp || !sym_name || !sym_name[0] || !out_va)
		return -EINVAL;
	if (read_at(fp, base_off, &eh, sizeof(eh)) != 0)
		return -EIO;
	if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
	    eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
	    eh.e_machine != EM_AARCH64 || eh.e_shentsize < sizeof(Elf64_Shdr) ||
	    !eh.e_shoff || !eh.e_shnum || eh.e_shnum > 4096u)
		return -EINVAL;
	secs = (Elf64_Shdr *)calloc(eh.e_shnum, sizeof(*secs));
	if (!secs)
		return -ENOMEM;
	for (uint16_t i = 0; i < eh.e_shnum; i++) {
		if (read_at(fp, base_off + eh.e_shoff + (uint64_t)i * eh.e_shentsize,
		    &secs[i], sizeof(Elf64_Shdr)) != 0) {
			rc = -EIO;
			goto out;
		}
	}

	for (uint16_t i = 0; i < eh.e_shnum; i++) {
		const Elf64_Shdr *sh = &secs[i];
		const Elf64_Shdr *str;
		uint8_t *syms = NULL;
		uint8_t *strs = NULL;
		if (sh->sh_type != SHT_DYNSYM && sh->sh_type != SHT_SYMTAB)
			continue;
		if (sh->sh_entsize != sizeof(Elf64_Sym) || sh->sh_link >= eh.e_shnum ||
		    !sh->sh_size || sh->sh_size > 64u * 1024u * 1024u)
			continue;
		str = &secs[sh->sh_link];
		if (str->sh_type != SHT_STRTAB || !str->sh_size ||
		    str->sh_size > 32u * 1024u * 1024u)
			continue;
		syms = (uint8_t *)malloc((size_t)sh->sh_size);
		strs = (uint8_t *)malloc((size_t)str->sh_size);
		if (!syms || !strs) {
			free(syms);
			free(strs);
			rc = -ENOMEM;
			goto out;
		}
		if (read_at(fp, base_off + sh->sh_offset, syms, (size_t)sh->sh_size) != 0 ||
		    read_at(fp, base_off + str->sh_offset, strs, (size_t)str->sh_size) != 0) {
			free(syms);
			free(strs);
			rc = -EIO;
			goto out;
		}
		for (size_t off = 0; off + sizeof(Elf64_Sym) <= (size_t)sh->sh_size;
		    off += sh->sh_entsize) {
			Elf64_Sym sym;
			uint8_t type;
			if (off + sizeof(sym) > (size_t)sh->sh_size)
				break;
			memcpy(&sym, syms + off, sizeof(sym));
			if (sym.st_shndx == SHN_UNDEF || sym.st_name >= str->sh_size)
				continue;
			if (!memchr(strs + sym.st_name, 0, (size_t)str->sh_size - sym.st_name))
				continue;
			if (strcmp((const char *)strs + sym.st_name, sym_name) != 0)
				continue;
			type = ELF64_ST_TYPE(sym.st_info);
			if (type != STT_FUNC && type != STT_GNU_IFUNC && type != STT_NOTYPE)
				continue;
			if (!sym.st_value)
				continue;
			if (type == STT_FUNC || type == STT_GNU_IFUNC) {
				*out_va = sym.st_value;
				free(syms);
				free(strs);
				rc = 0;
				goto out;
			}
			if (!have_fallback) {
				fallback = sym.st_value;
				have_fallback = 1;
			}
		}
		free(syms);
		free(strs);
	}
	if (have_fallback) {
		*out_va = fallback;
		rc = 0;
	}
out:
	free(secs);
	return rc;
}

static int parse_elf_loads(FILE *fp, uint64_t base_off, uint64_t page_size,
	struct kt_elf_info *out) {
	Elf64_Ehdr eh;
	int found = 0;

	if (read_at(fp, base_off, &eh, sizeof(eh)) != 0)
		return -EIO;
	if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
	    eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
	    eh.e_machine != EM_AARCH64 ||
	    eh.e_phentsize < sizeof(Elf64_Phdr) ||
	    eh.e_phnum == 0 || eh.e_phnum > 128u)
		return -EINVAL;

	for (uint16_t i = 0; i < eh.e_phnum; i++) {
		Elf64_Phdr ph;
		uint64_t ph_off = base_off + eh.e_phoff + (uint64_t)i * eh.e_phentsize;
		if (read_at(fp, ph_off, &ph, sizeof(ph)) != 0)
			return -EIO;
		if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X) || !ph.p_memsz)
			continue;

		uint64_t seg_va = ph.p_vaddr & ~(page_size - 1ULL);
		uint64_t seg_end = (ph.p_vaddr + ph.p_memsz + page_size - 1ULL) &
			~(page_size - 1ULL);
		uint64_t file_off = ph.p_offset & ~(page_size - 1ULL);

		if (out->range_count < KTRACE_MAX_RANGES) {
			out->rel_ranges[out->range_count].start = seg_va;
			out->rel_ranges[out->range_count].end = seg_end;
			out->range_count++;
		}
		if (ph.p_filesz > 0) {
			out->trigger_file_off = base_off + file_off;
			out->trigger_seg_vaddr = seg_va;
			found = 1;
		}
	}

	return found ? 0 : -ENOENT;
}

static int resolve_file_so_ex(const char *path, const char *so_name,
	uint64_t page_size, const char *sym_name, struct kt_elf_info *out,
	uint64_t *sym_va_out) {
	FILE *fp;
	uint8_t magic[4];
	uint64_t data_off = 0;
	int rc;

	if (!path || !path[0] || !out)
		return -EINVAL;
	if (strlen(kt_path_basename(path)) >= sizeof(out->match_name))
		return -ENAMETOOLONG;
	if (!page_size)
		page_size = 4096ULL;

	memset(out, 0, sizeof(*out));
	fp = fopen(path, "rb");
	if (!fp)
		return -errno;

	if (fread(magic, 1, sizeof(magic), fp) != sizeof(magic)) {
		fclose(fp);
		return -EIO;
	}

	if (magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4) {
		char entry[256];
		const char *base_so = so_name ? kt_path_basename(so_name) : "";
		if (!base_so[0]) {
			fclose(fp);
			return -EINVAL;
		}
		snprintf(entry, sizeof(entry), "lib/arm64-v8a/%s", base_so);
		rc = find_zip_stored_entry(fp, entry, &data_off);
		if (rc != 0) {
			snprintf(entry, sizeof(entry), "lib/arm64/%s", base_so);
			rc = find_zip_stored_entry(fp, entry, &data_off);
		}
		if (rc != 0) {
			fclose(fp);
			return rc;
		}
	}

	rc = parse_elf_loads(fp, data_off, page_size, out);
	if (rc == 0 && sym_name) {
		if (!sym_va_out) {
			fclose(fp);
			return -EINVAL;
		}
		rc = lookup_symbol_in_fp(fp, data_off, sym_name, sym_va_out);
	}
	fclose(fp);
	if (rc != 0)
		return rc;

	snprintf(out->match_name, sizeof(out->match_name), "%s", kt_path_basename(path));
	return 0;
}

int kt_resolve_file_so(const char *path, const char *so_name,
	uint64_t page_size, struct kt_elf_info *out) {
	return resolve_file_so_ex(path, so_name, page_size, NULL, out, NULL);
}

int kt_resolve_file_so_symbol(const char *path, const char *so_name,
	uint64_t page_size, const char *sym_name, struct kt_elf_info *out,
	uint64_t *sym_va_out) {
	if (!sym_name || !sym_name[0] || !sym_va_out)
		return -EINVAL;
	return resolve_file_so_ex(path, so_name, page_size, sym_name, out, sym_va_out);
}

static int resolve_pkg_so_ex(const char *pkg, const char *so_name,
	uint64_t page_size, const char *sym_name, struct kt_elf_info *out,
	uint64_t *sym_va_out) {
	char cmd[320];
	char line[640];
	char apks[16][512];
	uint32_t apk_count = 0;
	FILE *fp;
	const char *base_so;
	int last_rc = -ENOENT;

	if (!kt_valid_pkg_name(pkg) || !so_name || !so_name[0] || !out)
		return -EINVAL;

	base_so = kt_path_basename(so_name);
	snprintf(cmd, sizeof(cmd), "pm path %s 2>/dev/null", pkg);
	fp = popen(cmd, "r");
	if (!fp)
		return -errno;

	while (fgets(line, sizeof(line), fp) && apk_count < 16u) {
		size_t n = strlen(line);
		while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
			line[--n] = '\0';
		if (strncmp(line, "package:", 8) == 0 && line[8]) {
			snprintf(apks[apk_count], sizeof(apks[apk_count]), "%s", line + 8);
			apk_count++;
		}
	}
	pclose(fp);

	if (!apk_count)
		return -ENOENT;

	char dir[512];
	snprintf(dir, sizeof(dir), "%s", apks[0]);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		char cand[640];
		snprintf(cand, sizeof(cand), "%s/lib/arm64/%s", dir, base_so);
		if (access(cand, R_OK) == 0) {
			last_rc = resolve_file_so_ex(cand, base_so, page_size, sym_name, out, sym_va_out);
			if (last_rc == 0)
				return 0;
		}
		snprintf(cand, sizeof(cand), "%s/lib/arm64-v8a/%s", dir, base_so);
		if (access(cand, R_OK) == 0) {
			last_rc = resolve_file_so_ex(cand, base_so, page_size, sym_name, out, sym_va_out);
			if (last_rc == 0)
				return 0;
		}
	}

	for (uint32_t i = 0; i < apk_count; i++) {
		last_rc = resolve_file_so_ex(apks[i], base_so, page_size, sym_name, out, sym_va_out);
		if (last_rc == 0)
			return 0;
	}
	return last_rc == -EIO || last_rc == -EINVAL ? last_rc : -ENOENT;
}

int kt_resolve_pkg_so(const char *pkg, const char *so_name,
	uint64_t page_size, struct kt_elf_info *out) {
	return resolve_pkg_so_ex(pkg, so_name, page_size, NULL, out, NULL);
}

int kt_resolve_pkg_so_symbol(const char *pkg, const char *so_name,
	uint64_t page_size, const char *sym_name, struct kt_elf_info *out,
	uint64_t *sym_va_out) {
	if (!sym_name || !sym_name[0] || !sym_va_out)
		return -EINVAL;
	return resolve_pkg_so_ex(pkg, so_name, page_size, sym_name, out, sym_va_out);
}

int kt_find_so_path(const char *so_name, char *out, size_t out_size) {
	static const char *const dirs[] = {
		"/data/local/tmp",
		"/system/lib64",
		"/system_ext/lib64",
		"/vendor/lib64",
		"/product/lib64",
		"/apex/com.android.runtime/lib64/bionic",
		"/apex/com.android.art/lib64",
		"/apex/com.android.conscrypt/lib64",
		"/apex/com.android.i18n/lib64",
	};
	const char *base;
	size_t i;

	if (!so_name || !so_name[0] || !out || out_size < 2u)
		return -EINVAL;
	base = kt_path_basename(so_name);
	if (!base[0])
		return -EINVAL;
	if (strchr(so_name, '/')) {
		if (strlen(so_name) >= out_size)
			return -ENAMETOOLONG;
		if (access(so_name, R_OK) == 0) {
			snprintf(out, out_size, "%s", so_name);
			return 0;
		}
	}
	for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		if (snprintf(out, out_size, "%s/%s", dirs[i], base) >= (int)out_size)
			continue;
		if (access(out, R_OK) == 0)
			return 0;
	}
	return -ENOENT;
}

static int lookup_symbol_in_path(const char *path, const char *so_name,
	const char *sym_name, uint64_t *sym_va_out) {
	FILE *fp;
	uint8_t magic[4];
	uint64_t data_off = 0;
	int rc;

	fp = fopen(path, "rb");
	if (!fp)
		return -errno;
	if (fread(magic, 1, sizeof(magic), fp) != sizeof(magic)) {
		fclose(fp);
		return -EIO;
	}
	if (magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4) {
		char entry[256];
		const char *base_so = kt_path_basename(so_name);
		snprintf(entry, sizeof(entry), "lib/arm64-v8a/%s", base_so);
		rc = find_zip_stored_entry(fp, entry, &data_off);
		if (rc != 0) {
			snprintf(entry, sizeof(entry), "lib/arm64/%s", base_so);
			rc = find_zip_stored_entry(fp, entry, &data_off);
		}
		if (rc != 0) {
			fclose(fp);
			return rc;
		}
	}
	rc = lookup_symbol_in_fp(fp, data_off, sym_name, sym_va_out);
	fclose(fp);
	return rc;
}

int kt_resolve_pid_so_symbol(int32_t pid, const char *so_name,
	const char *sym_name, uint64_t *sym_va_out) {
	char maps_path[64];
	char line[1024];
	char so_path[512] = {0};
	char apks[8][512];
	uint32_t apk_count = 0;
	FILE *fp;
	int rc = -ENOENT;
	int last_rc = -ENOENT;

	if (pid <= 0 || !so_name || !so_name[0] || !sym_name || !sym_name[0] || !sym_va_out)
		return -EINVAL;
	snprintf(maps_path, sizeof(maps_path), "/proc/%d/maps", pid);
	fp = fopen(maps_path, "r");
	if (!fp)
		return -errno;
	while (fgets(line, sizeof(line), fp)) {
		char *slash = strchr(line, '/');
		const char *base;
		size_t n;
		char *end;
		if (!slash || strstr(slash, " (deleted)"))
			continue;
		n = strlen(slash);
		while (n > 0 && (slash[n - 1] == '\n' || slash[n - 1] == '\r' || slash[n - 1] == ' '))
			slash[--n] = '\0';
		base = kt_path_basename(slash);
		if (!strcmp(base, kt_path_basename(so_name)) && !so_path[0] &&
		    strlen(slash) < sizeof(so_path))
			snprintf(so_path, sizeof(so_path), "%s", slash);
		end = slash + strlen(slash);
		if (end - slash > 4 && !strcmp(end - 4, ".apk") && apk_count < 8u) {
			uint32_t i;
			int dup = 0;
			for (i = 0; i < apk_count; i++)
				if (!strcmp(apks[i], slash)) {
					dup = 1;
					break;
				}
			if (!dup && strlen(slash) < sizeof(apks[0]))
				snprintf(apks[apk_count++], sizeof(apks[0]), "%s", slash);
		}
	}
	fclose(fp);
	if (so_path[0]) {
		last_rc = lookup_symbol_in_path(so_path, so_name, sym_name, sym_va_out);
		if (last_rc == 0)
			return 0;
	}
	for (uint32_t i = 0; i < apk_count; i++) {
		rc = lookup_symbol_in_path(apks[i], so_name, sym_name, sym_va_out);
		if (rc == 0)
			return 0;
		last_rc = rc;
	}
	return last_rc;
}

int kt_force_stop_pkg(const char *pkg) {
	char cmd[320];

	if (!kt_valid_pkg_name(pkg))
		return -EINVAL;
	snprintf(cmd, sizeof(cmd), "am force-stop %s >/dev/null 2>&1", pkg);
	return system(cmd) == 0 ? 0 : -EIO;
}

static int build_launch_component(const char *pkg, const char *activity,
	char *out, size_t out_size) {
	size_t plen;
	size_t i;

	if (!pkg || !activity || !activity[0] || !out)
		return -EINVAL;
	plen = strlen(pkg);
	if (!strchr(activity, '/')) {
		if (strlen(activity) + plen + 2u > out_size)
			return -ENAMETOOLONG;
		snprintf(out, out_size, "%s/%s", pkg, activity);
	} else {
		if (strncmp(activity, pkg, plen) != 0 || activity[plen] != '/')
			return -EINVAL;
		if (strlen(activity) >= out_size)
			return -ENAMETOOLONG;
		snprintf(out, out_size, "%s", activity);
	}
	i = plen + 1u;
	if (!out[i])
		return -EINVAL;
	for (; out[i]; i++) {
		unsigned char c = (unsigned char)out[i];
		if (!isalnum(c) && c != '.' && c != '_' && c != '$')
			return -EINVAL;
	}
	return 0;
}

int kt_launch_pkg_activity(const char *pkg, const char *activity, uint32_t retries) {
	char cmd[640];
	char component[512];
	uint32_t attempt;

	if (!kt_valid_pkg_name(pkg))
		return -EINVAL;
	if (activity && build_launch_component(pkg, activity, component, sizeof(component)) != 0)
		return -EINVAL;
	if (!retries)
		retries = 1;
	if (retries > 10u)
		retries = 10u;
	for (attempt = 0; attempt < retries; attempt++) {
		if (activity)
			snprintf(cmd, sizeof(cmd),
				"am start -n %s >/dev/null 2>&1", component);
		else
			snprintf(cmd, sizeof(cmd),
				"monkey -p %s -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1",
				pkg);
		if (system(cmd) == 0)
			return 0;
		if (attempt + 1u < retries)
			usleep(500000);
	}
	return -EIO;
}

int kt_launch_pkg(const char *pkg) {
	return kt_launch_pkg_activity(pkg, NULL, 1);
}

static int mem_read_at(int fd, uint64_t va, void *buf, size_t len) {
	size_t done = 0;

	while (done < len) {
		ssize_t n = pread(fd, (char *)buf + done, len - done, (off_t)(va + done));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -EIO;
		}
		if (n == 0)
			return -EIO;
		done += (size_t)n;
	}
	return 0;
}

static int mem_read_str(int fd, uint64_t va, char *buf, size_t size) {
	uint64_t start = va;
	size_t done = 0;

	while (done + 1u < size) {
		char chunk[64];
		size_t want = sizeof(chunk);
		ssize_t n;
		size_t i;

		if (want > size - 1u - done)
			want = size - 1u - done;
		n = pread(fd, chunk, want, (off_t)(start + done));
		if (n <= 0) {
			if (n < 0 && errno == EINTR)
				continue;
			break;
		}
		for (i = 0; i < (size_t)n; i++) {
			buf[done++] = chunk[i];
			if (!chunk[i]) {
				buf[done] = '\0';
				return 0;
			}
		}
	}
	buf[done] = '\0';
	return done ? 0 : -EIO;
}

static int mem_find_symbol(int fd, uint64_t bias, uint64_t symtab_va,
	uint64_t strtab_va, uint64_t count, const char *name, uint64_t *va_out) {
	uint64_t i;
	char sym_name[192];

	if (!symtab_va || !strtab_va || !count)
		return -ENOENT;
	if (count > 131072u)
		count = 131072u;
	for (i = 0; i < count; i++) {
		Elf64_Sym sym;

		if (mem_read_at(fd, symtab_va + i * sizeof(sym), &sym, sizeof(sym)) != 0)
			continue;
		if (!sym.st_name)
			continue;
		if (mem_read_str(fd, strtab_va + sym.st_name, sym_name, sizeof(sym_name)) != 0)
			continue;
		if (strcmp(sym_name, name) == 0 && sym.st_value) {
			*va_out = bias + sym.st_value;
			return 0;
		}
	}
	return -ENOENT;
}

static int mem_elf_sections(int fd, uint64_t base_va, uint64_t bias,
	const Elf64_Ehdr *eh, const char *name, uint64_t *va_out) {
	Elf64_Shdr *sh = NULL;
	uint64_t count;
	uint64_t i;
	uint32_t t;
	uint64_t table_va[2] = {base_va + eh->e_shoff, bias + eh->e_shoff};
	int rc = -ENOENT;

	if (!eh->e_shoff || !eh->e_shnum || eh->e_shnum > 2048u ||
	    eh->e_shentsize != sizeof(Elf64_Shdr))
		return -ENOENT;
	count = eh->e_shnum;
	sh = (Elf64_Shdr *)malloc((size_t)count * sizeof(*sh));
	if (!sh)
		return -ENOMEM;
	for (t = 0; t < 2u; t++) {
		if (mem_read_at(fd, table_va[t], sh, (size_t)count * sizeof(*sh)) != 0)
			continue;
		for (i = 0; i < count; i++) {
			uint64_t sym_va;
			uint64_t str_va;
			uint64_t num;
			Elf64_Shdr *link;

			if (sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM)
				continue;
			if (!sh[i].sh_link || sh[i].sh_link >= count || sh[i].sh_entsize != sizeof(Elf64_Sym))
				continue;
			link = &sh[sh[i].sh_link];
			sym_va = sh[i].sh_addr ? bias + sh[i].sh_addr : base_va + sh[i].sh_offset;
			str_va = link->sh_addr ? bias + link->sh_addr : base_va + link->sh_offset;
			num = sh[i].sh_size / sizeof(Elf64_Sym);
			if (mem_find_symbol(fd, bias, sym_va, str_va, num, name, va_out) == 0) {
				rc = 0;
				break;
			}
		}
		if (rc == 0)
			break;
	}
	free(sh);
	return rc;
}

static int mem_elf_dynamic(int fd, uint64_t bias, uint64_t dyn_va,
	const char *name, uint64_t *va_out) {
	uint64_t symtab = 0;
	uint64_t strtab = 0;
	uint64_t hash = 0;
	uint64_t gnu_hash = 0;
	uint64_t count = 0;
	uint32_t i;

	for (i = 0; i < 256u; i++) {
		Elf64_Dyn dyn;

		if (mem_read_at(fd, dyn_va + i * sizeof(dyn), &dyn, sizeof(dyn)) != 0)
			break;
		if (dyn.d_tag == DT_NULL)
			break;
		if (dyn.d_tag == DT_SYMTAB)
			symtab = dyn.d_un.d_ptr;
		else if (dyn.d_tag == DT_STRTAB)
			strtab = dyn.d_un.d_ptr;
		else if (dyn.d_tag == DT_HASH)
			hash = dyn.d_un.d_ptr;
		else if (dyn.d_tag == DT_GNU_HASH)
			gnu_hash = dyn.d_un.d_ptr;
	}
	if (!symtab || !strtab)
		return -ENOENT;
	if (hash) {
		uint32_t hdr[2];
		if (mem_read_at(fd, bias + hash, hdr, sizeof(hdr)) != 0)
			return -EIO;
		count = hdr[1];
	} else if (gnu_hash) {
		uint32_t hdr[4];
		uint64_t buckets_va;
		uint64_t chains_va;
		uint64_t max_idx = 0;
		uint32_t b;

		if (mem_read_at(fd, bias + gnu_hash, hdr, sizeof(hdr)) != 0)
			return -EIO;
		buckets_va = bias + gnu_hash + 16u + (uint64_t)hdr[2] * 8u;
		chains_va = buckets_va + (uint64_t)hdr[0] * 4u;
		for (b = 0; b < hdr[0]; b++) {
			uint32_t bucket;
			uint64_t idx;

			if (mem_read_at(fd, buckets_va + (uint64_t)b * 4u, &bucket, 4) != 0)
				continue;
			if (!bucket)
				continue;
			idx = bucket;
			for (;;) {
				uint32_t chain;
				if (idx >= 131072u)
					break;
				if (mem_read_at(fd, chains_va + (idx - hdr[1]) * 4u, &chain, 4) != 0)
					break;
				if (chain & 1u) {
					idx++;
					break;
				}
				idx++;
			}
			if (idx > max_idx)
				max_idx = idx;
		}
		count = max_idx;
	}
	return mem_find_symbol(fd, bias, bias + symtab, bias + strtab, count, name, va_out);
}

int kt_resolve_mem_elf_symbol(int32_t pid, uint64_t base_va, const char *sym_name,
	struct kt_mem_elf_info *out) {
	char path[64];
	int fd;
	Elf64_Ehdr eh;
	Elf64_Phdr ph[64];
	uint32_t i;
	uint64_t min_vaddr = ~0ULL;
	uint64_t dyn_va = 0;
	uint64_t bias;
	int rc = -ENOENT;

	if (pid <= 0 || !base_va || !sym_name || !sym_name[0] || !out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	snprintf(path, sizeof(path), "/proc/%d/mem", pid);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	if (mem_read_at(fd, base_va, &eh, sizeof(eh)) != 0) {
		rc = -EIO;
		goto out;
	}
	if (eh.e_ident[0] != ELFMAG0 || eh.e_ident[1] != ELFMAG1 ||
	    eh.e_ident[2] != ELFMAG2 || eh.e_ident[3] != ELFMAG3 ||
	    eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_machine != EM_AARCH64 ||
	    !eh.e_phnum || eh.e_phnum > 64u || eh.e_phentsize != sizeof(Elf64_Phdr)) {
		rc = -EINVAL;
		goto out;
	}
	if (mem_read_at(fd, base_va + eh.e_phoff, ph, (size_t)eh.e_phnum * sizeof(ph[0])) != 0) {
		rc = -EIO;
		goto out;
	}
	for (i = 0; i < eh.e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		if (ph[i].p_vaddr < min_vaddr)
			min_vaddr = ph[i].p_vaddr;
	}
	if (min_vaddr == ~0ULL || base_va < min_vaddr) {
		rc = -EINVAL;
		goto out;
	}
	bias = base_va - min_vaddr;
	for (i = 0; i < eh.e_phnum; i++) {
		if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X) && ph[i].p_memsz) {
			uint64_t start = bias + ph[i].p_vaddr;
			uint64_t end = start + ph[i].p_memsz;
			if (out->range_count < KTRACE_MAX_RANGES && end > start) {
				out->ranges[out->range_count].start = start;
				out->ranges[out->range_count].end = end;
				out->range_count++;
			}
		} else if (ph[i].p_type == PT_DYNAMIC) {
			dyn_va = bias + ph[i].p_vaddr;
		}
	}
	out->base = bias;
	rc = mem_elf_sections(fd, base_va, bias, &eh, sym_name, &out->sym_va);
	if (rc != 0 && dyn_va)
		rc = mem_elf_dynamic(fd, bias, dyn_va, sym_name, &out->sym_va);
	if (rc != 0)
		out->sym_va = 0;
	out:
	close(fd);
	return rc;
}
