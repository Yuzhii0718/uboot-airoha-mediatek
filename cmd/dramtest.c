// SPDX-License-Identifier: GPL-2.0+

#include <cli.h>
#include <command.h>
#include <console.h>
#include <fdtdec.h>
#include <linux/errno.h>
#include <linux/libfdt.h>
#include <mapmem.h>
#include <time.h>
#include <vsprintf.h>
#include <asm/global_data.h>
#include <linux/kernel.h>
#include <linux/sizes.h>

DECLARE_GLOBAL_DATA_PTR;

struct dram_range {
	ulong start;
	ulong end;
};

#define DRAMTEST_STACK_GUARD		SZ_1M
#define DRAMTEST_MAX_RESERVED_RANGES	128
#define DRAMTEST_MAX_TEST_RANGES	128

struct dramtest_progress {
	ulong pass;
	ulong pass_limit;
	ulong total_size;
	ulong completed;
	ulong pass_start;
};

static int dramtest_add_reserved_range(struct dram_range *ranges,
				       uint *range_count, u64 start, u64 end)
{
	if (end < start)
		return -EINVAL;

	if (start > (u64)~0UL)
		return 0;
	end = min_t(u64, end, (u64)~0UL);

	if (*range_count >= DRAMTEST_MAX_RESERVED_RANGES) {
		printf("Too many reserved DRAM ranges (max %u)\n",
		       DRAMTEST_MAX_RESERVED_RANGES);
		return -E2BIG;
	}

	ranges[*range_count].start = start;
	ranges[*range_count].end = end;
	(*range_count)++;

	return 0;
}

static int dramtest_get_reserved_ranges(struct dram_range *ranges,
					uint *range_count)
{
	const void *fdt = gd->fdt_blob;
	struct fdt_resource res;
	u64 addr, size;
	int reserved, subnode, parent, len, na, ns, ret;
	const fdt32_t *reg;
	uint i, reg_count;

	*range_count = 0;
	if (!fdt || fdt_check_header(fdt)) {
		printf("No valid control device tree available\n");
		return -EINVAL;
	}

	if (gd->mon_len) {
		ret = dramtest_add_reserved_range(ranges, range_count,
						  gd->relocaddr,
						  (u64)gd->relocaddr +
						  gd->mon_len - 1);
		if (ret)
			return ret;
	}

	addr = map_to_sysmem(gd->fdt_blob);
	size = fdt_totalsize(fdt);
	if (size) {
		ret = dramtest_add_reserved_range(ranges, range_count, addr,
						  addr + size - 1);
		if (ret)
			return ret;
	}

	reserved = fdt_num_mem_rsv(fdt);
	if (reserved < 0)
		return reserved;

	for (i = 0; i < reserved; i++) {
		ret = fdt_get_mem_rsv(fdt, i, &addr, &size);
		if (ret)
			return ret;
		if (!size)
			continue;

		ret = dramtest_add_reserved_range(ranges, range_count, addr,
						  addr + size - 1);
		if (ret)
			return ret;
	}

	reserved = fdt_subnode_offset(fdt, 0, "reserved-memory");
	if (reserved == -FDT_ERR_NOTFOUND)
		return 0;
	if (reserved < 0)
		return reserved;

	fdt_for_each_subnode(subnode, fdt, reserved) {
		if (!fdtdec_get_is_enabled(fdt, subnode))
			continue;

		reg = fdt_getprop(fdt, subnode, "reg", &len);
		if (!reg) {
			const char *name = fdt_get_name(fdt, subnode, NULL);

			if (fdt_getprop(fdt, subnode, "size", NULL)) {
				printf("Dynamic reserved-memory node '%s' has no fixed reg range\n",
				       name);
				puts("Cannot test safely\n");
			} else {
				printf("Reserved-memory node '%s' has no reg property\n",
				       name);
			}
			return -EINVAL;
		}

		parent = fdt_parent_offset(fdt, subnode);
		if (parent < 0)
			return parent;
		na = fdt_address_cells(fdt, parent);
		ns = fdt_size_cells(fdt, parent);
		if (na <= 0 || ns <= 0 || len <= 0 ||
		    len % ((na + ns) * sizeof(fdt32_t))) {
			printf("Invalid reg property in reserved-memory node\n");
			return -EINVAL;
		}

		reg_count = len / ((na + ns) * sizeof(fdt32_t));
		for (i = 0; i < reg_count; i++) {
			u64 reg_size = fdtdec_get_number(reg + i * (na + ns) +
							 na, ns);

			if (!reg_size) {
				printf("Zero-sized reg in reserved-memory node\n");
				return -EINVAL;
			}
			ret = fdt_get_resource(fdt, subnode, "reg", i, &res);
			if (ret)
				return ret;

			ret = dramtest_add_reserved_range(ranges, range_count,
							  res.start, res.end);
			if (ret)
				return ret;
		}
	}

	if (subnode != -FDT_ERR_NOTFOUND)
		return subnode;

	return 0;
}

static bool dramtest_next_range(const struct dram_range *reserved,
				uint reserved_count, ulong *cursor,
				ulong limit, ulong *start, ulong *end)
{
	ulong next;
	uint i;

	while (*cursor < limit) {
		next = limit;
		for (i = 0; i < reserved_count; i++) {
			if (reserved[i].end < *cursor)
				continue;
			if (reserved[i].start <= *cursor) {
				*cursor = reserved[i].end + 1;
				break;
			}
			next = min(next, reserved[i].start);
		}

		if (i < reserved_count)
			continue;

		*start = *cursor;
		*end = next - 1;
		*cursor = next;
		return true;
	}

	return false;
}

static void
dramtest_print_progress(const struct dramtest_progress *progress)
{
	unsigned long long percent;

	percent = (unsigned long long)progress->completed * 100 /
		  progress->total_size;

	printf("Pass %lu", progress->pass);
	if (progress->pass_limit)
		printf("/%lu", progress->pass_limit);
	printf(": %3llu%% (%lu/%lu MiB)", percent,
	       progress->completed >> 20, progress->total_size >> 20);
}

static int dramtest_range(ulong start, ulong end,
			  struct dramtest_progress *progress)
{
	ulong range_size = end - start + 1;
	ulong range_start_time = get_timer(0);
	ulong elapsed;
	unsigned long long eta = 0;
	int ret;

	dramtest_print_progress(progress);
	printf(" testing full range 0x%08lx-0x%08lx\n", start, end);
	ret = run_commandf("mtest 0x%08lx 0x%08lx 0 1", start, end);
	if (ret)
		return ret;

	progress->completed += range_size;
	elapsed = get_timer(progress->pass_start);
	if (progress->completed < progress->total_size)
		eta = (unsigned long long)elapsed *
		      (progress->total_size - progress->completed) /
		      progress->completed;

	dramtest_print_progress(progress);
	printf(", range %lu s, elapsed %lu s, ETA %llu s\n",
	       get_timer(range_start_time) / 1000, elapsed / 1000, eta / 1000);

	return 0;
}

static int do_dramtest(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	struct dram_range reserved[DRAMTEST_MAX_RESERVED_RANGES];
	struct dram_range test_ranges[DRAMTEST_MAX_TEST_RANGES];
	ulong start, end, test_size, cursor, stack_limit;
	ulong iterations = 1, pass = 0, test_start_time;
	u64 bank_start, bank_top;
	uint bank, range, reserved_count, test_range_count;
	int ret;

	if (argc > 2)
		return CMD_RET_USAGE;

	if (argc == 2 && strict_strtoul(argv[1], 10, &iterations))
		return CMD_RET_USAGE;

	if (!gd->ram_size)
		return CMD_RET_FAILURE;

	ret = dramtest_get_reserved_ranges(reserved, &reserved_count);
	if (ret) {
		printf("Failed to parse reserved DRAM ranges: %d\n", ret);
		return CMD_RET_FAILURE;
	}

	test_range_count = 0;
	test_size = 0;
	stack_limit = gd->start_addr_sp > DRAMTEST_STACK_GUARD ?
		      gd->start_addr_sp - DRAMTEST_STACK_GUARD : 0;
	for (bank = 0; bank < CONFIG_NR_DRAM_BANKS; bank++) {
		bank_start = gd->dram[bank].start;
		if (!gd->dram[bank].size)
			continue;
		bank_top = bank_start + gd->dram[bank].size;
		if (bank_top <= bank_start || bank_top > (u64)~0UL) {
			printf("DRAM bank %u is outside the addressable range\n",
			       bank);
			return CMD_RET_FAILURE;
		}

		cursor = bank_start;
		if (stack_limit >= bank_start && stack_limit < bank_top)
			bank_top = stack_limit;
		while (dramtest_next_range(reserved, reserved_count, &cursor,
					   bank_top, &start, &end)) {
			if (test_range_count >= DRAMTEST_MAX_TEST_RANGES) {
				printf("Too many testable DRAM ranges\n");
				return CMD_RET_FAILURE;
			}
			test_ranges[test_range_count].start = start;
			test_ranges[test_range_count].end = end;
			test_range_count++;
			if (end - start + 1 > ~0UL - test_size) {
				printf("Testable DRAM size exceeds addressable size\n");
				return CMD_RET_FAILURE;
			}
			test_size += end - start + 1;
		}
	}

	if (!test_range_count || !test_size) {
		printf("No safe DRAM range to test\n");
		return CMD_RET_FAILURE;
	}

	printf("DRAM: %llu MiB total, %lu MiB testable\n",
	       (unsigned long long)(gd->ram_size >> 20), test_size >> 20);
	if (iterations) {
		printf("Testing %lu full pass(es)\n",
		       iterations);
	} else {
		puts("Repeating safe ranges until interrupted\n");
	}

	test_start_time = get_timer(0);
	for (;;) {
		struct dramtest_progress progress = {
			.pass = ++pass,
			.pass_limit = iterations,
			.total_size = test_size,
			.completed = 0,
			.pass_start = get_timer(0),
		};

		for (range = 0; range < test_range_count; range++) {
			ret = dramtest_range(test_ranges[range].start,
					     test_ranges[range].end, &progress);
			if (ret) {
				printf("DRAM test stopped after %lu s\n",
				       get_timer(test_start_time) / 1000);
				return ret;
			}
		}

		printf("Pass %lu complete in %lu s; total elapsed %lu s\n",
		       pass, get_timer(progress.pass_start) / 1000,
		       get_timer(test_start_time) / 1000);
		if (iterations && pass >= iterations)
			return 0;
		if (ctrlc()) {
			puts("Aborted\n");
			return 0;
		}
	}
}

U_BOOT_CMD(
	dramtest, 2, 0, do_dramtest,
	"test usable DRAM ranges",
	"[iterations]\n"
	"    - test all safe DRAM ranges; defaults to one iteration\n"
	"      use 0 iterations to continue until interrupted"
);
