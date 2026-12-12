#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "stats.h"
#include "observer.skel.h"

#define SAMPLE_INTERVAL_SEC 1

static volatile sig_atomic_t stopping;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
}

static int parse_pid(const char *str, pid_t *pid)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val <= 0 || val > INT_MAX)
		return -1;

	*pid = (pid_t)val;
	return 0;
}

static int print_sample(pid_t pid, const struct syscall_interval *delta)
{
	char line[512];
	time_t timestamp = time(NULL);

	if (timestamp == (time_t)-1) {
		perror("time");
		return -1;
	}
	if (stats_format_json(line, sizeof(line), timestamp, pid, delta)) {
		fprintf(stderr, "Failed to format stats\n");
		return -1;
	}
	if (fputs(line, stdout) == EOF || fflush(stdout) == EOF) {
		perror("Failed to write stats");
		return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	const struct sigaction action = {.sa_handler = on_signal};
	const __u32 key = 0;
	struct syscall_stats prev = {0};
	struct syscall_stats *values = NULL;
	struct observer_bpf *skel = NULL;
	int ret = 1;
	int num_cpus;
	pid_t pid;
	int err;

	if (argc != 2 || parse_pid(argv[1], &pid)) {
		fprintf(stderr, "Usage: %s PID\n", argv[0]);
		return 1;
	}

	num_cpus = libbpf_num_possible_cpus();
	if (num_cpus < 0) {
		fprintf(stderr, "Cannot determine CPU count: %s\n",
			strerror(-num_cpus));
		return 1;
	}

	if (sigaction(SIGINT, &action, NULL) ||
	    sigaction(SIGTERM, &action, NULL)) {
		perror("sigaction");
		return 1;
	}

	values = calloc((size_t)num_cpus, sizeof(*values));
	if (!values) {
		perror("calloc");
		goto out;
	}

	skel = observer_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF object\n");
		goto out;
	}
	skel->rodata->target_tgid = pid;

	err = observer_bpf__load(skel);
	if (err) {
		fprintf(stderr, "Failed to load BPF programs: %s\n",
			strerror(-err));
		goto out;
	}
	err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to attach BPF programs: %s\n",
			strerror(-err));
		goto out;
	}

	fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", pid);

	while (!stopping) {
		struct syscall_stats cur;
		struct syscall_interval delta;

		sleep(SAMPLE_INTERVAL_SEC);
		if (stopping)
			break;

		err = bpf_map__lookup_elem(
			skel->maps.stats, &key, sizeof(key), values,
			(size_t)num_cpus * sizeof(*values), 0);
		if (err) {
			if (err == -EINTR && stopping)
				break;
			fprintf(stderr, "Failed to read stats: %s\n",
				strerror(-err));
			goto out;
		}
		cur = stats_sum(values, num_cpus);
		delta = stats_delta(&cur, &prev);
		if (print_sample(pid, &delta))
			goto out;
		prev = cur;
	}
	ret = 0;

out:
	observer_bpf__destroy(skel);
	free(values);
	return ret;
}
