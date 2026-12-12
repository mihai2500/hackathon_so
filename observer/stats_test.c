#include <stdio.h>
#include <string.h>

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
		     "\"syscall_duration_histogram\":[1,2,3,4,5]}\n") == 0);
	CHECK(stats_format_json(line, 8, 1700000000, 42, &delta) == -1);

	const struct syscall_stats quiet = stats_sum(values, 3);
	delta = stats_delta(&quiet, &total);
	CHECK(delta.syscall_count == 0);
	CHECK(delta.stats.errors == 0);
	CHECK(delta.stats.unmatched_exits == 0);
	CHECK(delta.stats.start_failures == 0);
	for (int b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		CHECK(delta.stats.duration_hist[b] == 0);
	return 0;
}
