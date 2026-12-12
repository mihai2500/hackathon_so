#include <stdio.h>

#include "stats.h"

struct syscall_stats stats_sum(const struct syscall_stats *values, int num_cpus)
{
	struct syscall_stats total = {0};

	for (int cpu = 0; cpu < num_cpus; cpu++) {
		const struct syscall_stats *s = &values[cpu];

		for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
			total.duration_hist[b] += s->duration_hist[b];
		total.errors += s->errors;
		total.unmatched_exits += s->unmatched_exits;
		total.start_failures += s->start_failures;
	}
	return total;
}

struct syscall_interval stats_delta(const struct syscall_stats *current,
				    const struct syscall_stats *previous)
{
	struct syscall_interval delta = {0};

	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++) {
		delta.stats.duration_hist[b] =
			current->duration_hist[b] - previous->duration_hist[b];
		delta.syscall_count += delta.stats.duration_hist[b];
	}
	delta.stats.errors = current->errors - previous->errors;
	delta.stats.unmatched_exits =
		current->unmatched_exits - previous->unmatched_exits;
	delta.stats.start_failures =
		current->start_failures - previous->start_failures;
	return delta;
}

int stats_format_json(char *buf, size_t size, time_t timestamp, pid_t pid,
		      const struct syscall_interval *delta)
{
	const struct syscall_stats *s = &delta->stats;
	const __u64 *hist = s->duration_hist;
	int len;

	_Static_assert(SYSCALL_HIST_BUCKETS == 5, "Update JSON bucket list");
	len = snprintf(
		buf, size,
		"{\"timestamp\":%lld,\"pid\":%d,\"syscall_count\":%llu,"
		"\"syscall_errors\":%llu,\"unmatched_exits\":%llu,"
		"\"start_failures\":%llu,"
		"\"syscall_duration_histogram\":[%llu,%llu,%llu,%llu,%llu]}\n",
		(long long)timestamp, pid, delta->syscall_count, s->errors,
		s->unmatched_exits, s->start_failures, hist[0], hist[1],
		hist[2], hist[3], hist[4]);
	return len < 0 || (size_t)len >= size ? -1 : 0;
}
