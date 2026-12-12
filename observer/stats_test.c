#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>

#include "stats.h"

#define CHECK(expr)                                                       \
	do {                                                              \
		if (!(expr)) {                                            \
			fprintf(stderr, "Line %d: %s failed\n", __LINE__, \
				#expr);                                   \
			return 1;                                         \
		}                                                         \
	} while (0)

int main(void)
{
	const struct syscall_stats values[] = {
		{.duration_hist = {1, 2, 3, 4, 5},
		 .errors = 3,
		 .unmatched_exits = 7,
		 .start_failures = 5},
		{.duration_hist = {0}},
		{.duration_hist = {10, 20, 30, 40, 50},
		 .errors = 2,
		 .unmatched_exits = 4,
		 .start_failures = 8},
	};
	const struct syscall_stats previous = {
		.duration_hist = {10, 20, 30, 40, 50},
		.errors = 3,
		.unmatched_exits = 8,
		.start_failures = 9,
	};
	const struct syscall_stats total = stats_sum(values, 3);
	struct syscall_interval delta = stats_delta(&total, &previous);
	__u64 count = 0;
	char line[512];
	char expected[512];

	struct scheduler_stats cpu = {0};

	scheduler_switch(&cpu, 1, 0, 150, 100);
	CHECK(cpu.balance_ns == 50 && cpu.switches == 1);
	scheduler_switch(&cpu, 0, 1, 200, 100);
	scheduler_switch(&cpu, 1, 1, 250, 100);
	CHECK(cpu.balance_ns == -150 && cpu.switches == 2);
	scheduler_switch(&cpu, 1, 0, 300, 100);
	CHECK(cpu.balance_ns == 150 && cpu.switches == 3);

	CHECK(total.errors == 5);
	CHECK(total.unmatched_exits == 11);
	CHECK(total.start_failures == 13);
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++) {
		CHECK(total.duration_hist[b] == 11ULL * (b + 1));
		CHECK(delta.stats.duration_hist[b] == 1ULL + b);
		count += delta.stats.duration_hist[b];
	}
	CHECK(delta.stats.errors == 2);
	CHECK(delta.stats.unmatched_exits == 3);
	CHECK(delta.stats.start_failures == 4);
	CHECK(delta.syscall_count == count);
	CHECK(stats_format_json(line, sizeof(line), 1700000000, 42, &delta) ==
	      0);
	CHECK(strcmp(line,
		     "{\"timestamp\":1700000000,\"pid\":42,"
		     "\"syscall_count\":15,\"syscall_errors\":2,"
		     "\"unmatched_exits\":3,\"start_failures\":4,"
		     "\"syscall_duration_histogram\":[1,2,3,4,5],"
		     "\"top_syscalls\":[]}\n") == 0);
	CHECK(stats_format_json(line, 8, 1700000000, 42, &delta) == -1);

	const struct syscall_metrics per_cpu[] = {
		{.count = 2, .total_ns = 4200, .max_ns = 2600, .errors = 1},
		{0},
		{.count = 1, .total_ns = 3100, .max_ns = 3100},
	};
	const struct syscall_metrics read_stats = syscall_metrics_sum(per_cpu, 3);
	const struct syscall_metrics tied = {
		.count = 1, .total_ns = 7300, .max_ns = 7300,
	};
	const struct syscall_metrics short_call = {
		.count = 1, .total_ns = 900, .max_ns = 900,
	};
	const struct syscall_metrics idle = {0};

	CHECK(read_stats.count == 3);
	CHECK(read_stats.total_ns == 7300);
	CHECK(read_stats.max_ns == 3100);
	CHECK(read_stats.errors == 1);
	stats_top_add(&delta.top, SYS_write, &tied);
	stats_top_add(&delta.top, SYS_read, &read_stats);
	stats_top_add(&delta.top, SYSCALL_NR_LIMIT - 1, &short_call);
	stats_top_add(&delta.top, SYS_close, &idle);
	CHECK(delta.top.count == 3);
	CHECK(delta.top.entries[0].id == SYS_read);
	CHECK(delta.top.entries[1].id == SYS_write);
	CHECK(stats_format_json(line, sizeof(line), 1700000000, 42, &delta) == 0);
	snprintf(expected, sizeof(expected),
		 "\"top_syscalls\":["
		 "{\"name\":\"read\",\"id\":%d,\"count\":3,"
		 "\"total_us\":7,\"max_us\":3,\"errors\":1},"
		 "{\"name\":\"write\",\"id\":%d,\"count\":1,"
		 "\"total_us\":7,\"max_us\":7,\"errors\":0},"
		 "{\"name\":\"unknown\",\"id\":%d,\"count\":1,"
		 "\"total_us\":0,\"max_us\":0,\"errors\":0}]}\n",
		 SYS_read, SYS_write, SYSCALL_NR_LIMIT - 1);
	CHECK(strstr(line, expected));
	CHECK(stats_format_json(line, strlen(line), 1700000000, 42, &delta) == -1);
	stats_top_add(&delta.top, SYS_getpid, &short_call);
	stats_top_add(&delta.top, SYS_gettid, &short_call);
	stats_top_add(&delta.top, SYS_close, &tied);
	CHECK(delta.top.count == SYSCALL_TOP_COUNT);
	CHECK(delta.top.entries[2].id == SYS_close);
	CHECK(delta.top.entries[3].id == SYS_getpid);
	CHECK(delta.top.entries[4].id == SYS_gettid);

	const struct syscall_stats quiet = stats_sum(values, 3);
	delta = stats_delta(&quiet, &total);
	CHECK(delta.syscall_count == 0);
	CHECK(delta.stats.errors == 0);
	CHECK(delta.stats.unmatched_exits == 0);
	CHECK(delta.stats.start_failures == 0);
	CHECK(delta.top.count == 0);
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		CHECK(delta.stats.duration_hist[b] == 0);
	return 0;
}
