#ifndef OBSERVER_STATS_H
#define OBSERVER_STATS_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>
#include <linux/types.h>

#include "observer.h"

struct syscall_interval {
	struct syscall_stats stats;
	__u64 syscall_count;
};

struct syscall_stats stats_sum(const struct syscall_stats *values,
			       int num_cpus);
struct syscall_interval stats_delta(const struct syscall_stats *current,
				    const struct syscall_stats *previous);

/* Format one newline-terminated sample, returning -1 on error or truncation. */
int stats_format_json(char *buf, size_t size, time_t timestamp, pid_t pid,
		      const struct syscall_interval *delta);

#endif /* OBSERVER_STATS_H */
