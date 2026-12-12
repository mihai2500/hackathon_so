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

static int test_scheduler(void)
{
	struct syscall_stats slots[2] = {0};
	struct syscall_stats prev = {0}, cur;
	struct syscall_interval delta;
	char line[2048];

	/* A short burst spans the first boundary and ends on the second. */
	scheduler_switch(&slots[0].scheduler, 0, 1, 1750000, 1000000);
	cur = stats_sum(slots, 2, 2000000);
	delta = stats_delta(&cur, &prev, 1000000);
	CHECK(delta.cpu_percent == 25.0);
	CHECK(delta.stats.scheduler.switches == 0);
	CHECK(cur.scheduler.balance_ns == 250000);
	prev = cur;
	scheduler_switch(&slots[0].scheduler, 1, 0, 2250000, 1000000);
	cur = stats_sum(slots, 2, 2500000);
	delta = stats_delta(&cur, &prev, 500000);
	CHECK(delta.cpu_percent == 50.0);
	CHECK(delta.stats.scheduler.switches == 1);
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &delta) == 0);
	CHECK(strstr(line, "\"cpu_time_ms\":0.500000,\"cpu_percent\":50.000000,"
			   "\"cpu_migrations\":0,"
			   "\"event_drops\":0,"
			   "\"runnable_delay_ms\":0.000000,"
			   "\"runnable_delay_histogram_us\":[0,0,0,0,0],"
			   "\"off_cpu_time_ms\":0.000000,"
			   "\"off_cpu_blocked_ms\":0.000000,"
			   "\"off_cpu_runnable_ms\":0.000000,"
			   "\"off_cpu_histogram_us\":[0,0,0,0,0],"
			   "\"context_switches\":1}\n"));

	prev = cur;
	cur = stats_sum(slots, 2, 3000000);
	delta = stats_delta(&cur, &prev, 500000);
	CHECK(delta.cpu_percent == 0 && delta.stats.scheduler.switches == 0);
	CHECK(cur.scheduler.balance_ns == 500000);

	/* Two open slices, then another sample without any switch. */
	scheduler_switch(&slots[0].scheduler, 0, 1, 3000000, 1000000);
	scheduler_switch(&slots[1].scheduler, 0, 1, 3500000, 1000000);
	prev = cur;
	cur = stats_sum(slots, 2, 4000000);
	delta = stats_delta(&cur, &prev, 1000000);
	CHECK(delta.cpu_percent == 150.0);
	prev = cur;
	cur = stats_sum(slots, 2, 5000000);
	delta = stats_delta(&cur, &prev, 1000000);
	CHECK(delta.cpu_percent == 200.0 && delta.stats.scheduler.switches == 0);
	CHECK(cur.scheduler.balance_ns == 4000000);

	/* Both slots closed just before the previous clock read. */
	prev = cur;
	scheduler_switch(&slots[0].scheduler, 1, 0, 4999999, 1000000);
	scheduler_switch(&slots[1].scheduler, 1, 0, 4999999, 1000000);
	cur = stats_sum(slots, 2, 6000000);
	delta = stats_delta(&cur, &prev, 1000000);
	CHECK(delta.cpu_percent == 0 && delta.stats.scheduler.switches == 2);
	CHECK(delta.stats.scheduler.balance_ns == 4000000);
	return 0;
}

int main(void)
{
	const struct syscall_stats values[] = {
		{.duration_hist = {1, 2, 3, 4, 5},
		 .runnable = {.total_ns = 1200000, .hist = {0, 0, 0, 1, 0}},
		 .off_cpu = {.total_ns = 4200000, .hist = {0, 0, 0, 1, 0}},
		 .blocked_ns = 3000000,
		 .off_runnable_ns = 1200000,
		 .cpu_migrations = 7,
		 .event_drops = 7,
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
		.cpu_migrations = 2,
		.event_drops = 2,
		.errors = 3,
		.unmatched_exits = 8,
		.start_failures = 9,
	};
	const struct syscall_stats total = stats_sum(values, 3, 1000);
	struct syscall_interval delta = stats_delta(&total, &previous, 1000);
	__u64 count = 0;
	char line[2048];
	char expected[2048];

	struct scheduler_stats cpu = {0};

	scheduler_switch(&cpu, 1, 0, 150, 100);
	CHECK(cpu.balance_ns == 50 && cpu.switches == 1);
	scheduler_switch(&cpu, 0, 1, 200, 100);
	scheduler_switch(&cpu, 1, 1, 250, 100);
	CHECK(cpu.balance_ns == -150 && cpu.switches == 2);
	scheduler_switch(&cpu, 1, 0, 300, 100);
	CHECK(cpu.balance_ns == 150 && cpu.switches == 3);

	struct syscall_stats fault_cpus[2] = {0};
	fault_cpus[0].faults.minor = 4;
	fault_cpus[1].faults.major = 2;
	fault_cpus[1].faults.latency.hist[4] = 2;
	struct syscall_stats faults = stats_sum(fault_cpus, 2, 0);
	struct syscall_interval fd = stats_delta(&faults, &fault_cpus[0], 1);
	fd.show_faults = 1;
	CHECK(fd.stats.faults.latency.hist[4] == 2);
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == 0);
	CHECK(strstr(line, "\"page_faults\":2,\"minor_page_faults\":0,\"major_page_faults\":2,"));
	CHECK(stats_format_json(line, strlen(line), 1, 42, &fd) == -1);

	fd.show_rss = 1;
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == 0);
	CHECK(strstr(line, "\"rss_bytes\":null"));
	fd.rss_available = 1;
	fd.rss_bytes = 4294967296ULL;
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == 0);
	CHECK(strstr(line, "\"rss_bytes\":4294967296"));

	struct io_table prev_io = {0}, interval = {0};
	struct transfer_counts counts = {.reads = 1, .read_bytes = 12};

	CHECK(io_update(&prev_io, &interval, 81, counts) == 0);
	interval.used = 0;
	CHECK(io_update(&prev_io, &interval, 81, counts) == 0);
	CHECK(interval.used == 0);
	counts.reads++;
	counts.read_bytes += 4;
	CHECK(io_update(&prev_io, &interval, 81, counts) == 0);
	CHECK(interval.used == 1 && interval.entries[0].counts.read_bytes == 4);
	fd.io = &interval;
	fd.stats.io = interval.entries[0].counts;
	fd.elapsed_ns = 2000000000;
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == 0);
	CHECK(strstr(line, "\"io_bytes_per_second\":2.000,\"io_ops_per_second\":0.500"));
	CHECK(stats_format_json(line, strlen(line), 1, 42, &fd) == -1);

	CHECK(!request_finished(4096, 1024));
	CHECK(request_finished(3072, 3072));
	CHECK(request_finished(0, 0));
	struct syscall_stats disks[2] = {0};
	disks[0].disk.device.hist[0] = 4;
	disks[1].disk.device.hist[1] = 7;
	disks[1].disk.target.hist[1] = 2;
	struct syscall_stats disk_sum = stats_sum(disks, 2, 0);
	fd = stats_delta(&disk_sum, &disks[0], 1);
	fd.show_disk = 1;
	fd.disk_major = 8;
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == 0);
	CHECK(strstr(line, "\"block_io_requests\":2,"));
	CHECK(strstr(line, "\"id\":\"8:0\",\"requests\":7,"));

	struct slow_calls slow = {0};
	struct trace_event_record call = {.tid = 7, .nr = SYS_read, .duration_ns = 50};

	slow_add(&slow, &call, 2);
	call.tid = 8;
	slow_add(&slow, &call, 2);
	call.duration_ns = 100;
	slow_add(&slow, &call, 2);
	CHECK(slow.used == 2 && slow.calls[0].duration_ns == 100);
	CHECK(slow.calls[1].tid == 7);
	fd.slowest = &slow;
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == 0);
	CHECK(strstr(line, "\"slowest_calls\":[{\"name\":\"read\""));
	CHECK(stats_format_json(line, strlen(line), 1, 42, &fd) == -1);

	static struct syscall_metrics all[SYSCALL_NR_LIMIT];
	static char large[32768 + SYSCALL_NR_LIMIT * 192];

	for (size_t n = 0; n < SYSCALL_NR_LIMIT; n++)
		all[n] = (struct syscall_metrics){~0ULL, ~0ULL, ~0ULL, ~0ULL};
	fd.by_id = all;
	CHECK(stats_format_json(line, sizeof(line), 1, 42, &fd) == -1);
	CHECK(stats_format_json(large, sizeof(large), 1, 42, &fd) == 0);
	CHECK(strstr(large, "\"syscalls_by_id\":["));
	CHECK(strstr(large, "\"id\":1023,\"count\":18446744073709551615"));

	CHECK(test_scheduler() == 0);
	CHECK(total.errors == 5);
	CHECK(total.unmatched_exits == 11);
	CHECK(total.start_failures == 13);
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++) {
		CHECK(total.duration_hist[b] == 11ULL * (b + 1));
		CHECK(delta.stats.duration_hist[b] == 1ULL + b);
		count += delta.stats.duration_hist[b];
	}
	CHECK(delta.stats.cpu_migrations == 5);
	CHECK(delta.stats.event_drops == 5);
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
		     "\"top_syscalls\":[],\"cpu_time_ms\":0.000000,"
		     "\"cpu_percent\":0.000000,\"cpu_migrations\":5,"
		     "\"event_drops\":5,"
		     "\"runnable_delay_ms\":1.200000,"
		     "\"runnable_delay_histogram_us\":[0,0,0,1,0],"
		     "\"off_cpu_time_ms\":4.200000,"
		     "\"off_cpu_blocked_ms\":3.000000,"
		     "\"off_cpu_runnable_ms\":1.200000,"
		     "\"off_cpu_histogram_us\":[0,0,0,1,0],"
		     "\"context_switches\":0}\n") == 0);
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
		 "\"total_us\":0,\"max_us\":0,\"errors\":0}],",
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

	const struct syscall_stats quiet = stats_sum(values, 3, 1000);
	delta = stats_delta(&quiet, &total, 1000);
	CHECK(delta.syscall_count == 0);
	CHECK(delta.stats.off_cpu.total_ns == 0);
	CHECK(delta.stats.off_cpu.hist[3] == 0);
	CHECK(delta.stats.runnable.total_ns == 0);
	CHECK(delta.stats.runnable.hist[3] == 0);
	CHECK(delta.stats.cpu_migrations == 0);
	CHECK(delta.stats.event_drops == 0);
	CHECK(delta.stats.errors == 0);
	CHECK(delta.stats.unmatched_exits == 0);
	CHECK(delta.stats.start_failures == 0);
	CHECK(delta.top.count == 0);
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		CHECK(delta.stats.duration_hist[b] == 0);
	return 0;
}
