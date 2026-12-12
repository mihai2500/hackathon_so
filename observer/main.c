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

static volatile sig_atomic_t stopping;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
}

static __u64 monotonic_ns(const struct timespec *ts)
{
	return (__u64)ts->tv_sec * 1000000000ULL + ts->tv_nsec;
}

static int parse_positive(const char *str, int *value)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val <= 0 || val > INT_MAX)
		return -1;

	*value = (int)val;
	return 0;
}

static int alert_us;

static int write_event(void *ctx, void *data, size_t size)
{
	const struct trace_event_record *event = data;
	FILE *file = ctx;

	if (size != sizeof(*event))
		return -EINVAL;
	if (event->kind == EVENT_SYSCALL && alert_us &&
	    event->duration_ns >= (__u64)alert_us * 1000) {
		char delay[32] = "unknown";

		if (event->run_delay_ns != ~0ULL)
			snprintf(delay, sizeof(delay), "%llu", event->run_delay_ns);
		if (fprintf(stderr, "slow syscall=%s id=%u tid=%u duration_us=%llu "
				    "run_delay_ns=%s\n",
			    syscall_name(event->nr), event->nr, event->tid,
			    event->duration_ns / 1000, delay) < 0)
			return -EIO;
	}
	if (!file)
		return 0;
	if (event->kind != EVENT_SYSCALL) {
		const char *kind = event->kind == EVENT_THREAD_START ?
					   "thread_start" : "thread_exit";

		return fprintf(file, "{\"event\":\"%s\",\"pid\":%u,\"tid\":%u,"
				     "\"time_ns\":%llu}\n",
			       kind, event->tgid, event->tid, event->time_ns) < 0 ?
			       -EIO : 0;
	}
	if (fprintf(file, "{\"event\":\"syscall\",\"tid\":%u,\"time_ns\":%llu,"
			  "\"id\":%u,\"duration_ns\":%llu}\n",
		    event->tid, event->time_ns, event->nr, event->duration_ns) < 0)
		return -EIO;
	return 0;
}

static int print_sample(pid_t pid, const struct syscall_interval *delta)
{
	char line[2048];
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

static int read_syscall_top(const struct bpf_map *completed,
			    struct syscall_metrics *values, int num_cpus,
			    struct syscall_top *top)
{
	__u32 id;
	int err;

	/* Each interval starts empty, so retired counters are zero-based deltas. */
	while (!(err = bpf_map__get_next_key(completed, NULL, &id, sizeof(id)))) {
		struct syscall_metrics total;

		err = bpf_map__lookup_and_delete_elem(
			completed, &id, sizeof(id), values,
			(size_t)num_cpus * sizeof(*values), 0);
		if (err)
			return err;
		total = syscall_metrics_sum(values, num_cpus);
		stats_top_add(top, id, &total);
	}
	return err == -ENOENT ? 0 : err;
}

int main(int argc, char **argv)
{
	const struct sigaction action = {.sa_handler = on_signal};
	const __u32 key = 0;
	struct syscall_stats prev = {0};
	struct syscall_stats *values = NULL;
	struct syscall_metrics *syscall_values = NULL;
	struct observer_bpf *skel = NULL;
	const struct bpf_map *active_metrics, *idle_metrics;
	struct timespec deadline, sampled;
	__u64 previous_ns;
	int show_timing = getenv("OBSERVER_TIMING") != NULL;
	int quiet = 0;
	const char *log_path = NULL;
	int ret = 1;
	int num_cpus;
	pid_t pid;
	int err;

	int interval = 1, duration = 0, opt;
	const char *output = NULL, *event_path = NULL;
	struct ring_buffer *ring = NULL;
	FILE *events = NULL;
	long remaining;

	while ((opt = getopt(argc, argv, "i:d:o:l:e:a:qvh")) != -1) {
		switch (opt) {
		case 'a':
			if (parse_positive(optarg, &alert_us))
				goto usage;
			break;
		case 'e':
			event_path = optarg;
			break;
		case 'v':
			show_timing = 1;
			break;
		case 'q':
			quiet = 1;
			break;
		case 'l':
			log_path = optarg;
			break;
		case 'i':
			if (parse_positive(optarg, &interval))
				goto usage;
			break;
		case 'd':
			if (parse_positive(optarg, &duration))
				goto usage;
			break;
		case 'o':
			output = optarg;
			break;
		default:
			goto usage;
		}
	}
	if (argc - optind != 1 || parse_positive(argv[optind], &pid) ||
	    duration % interval || (quiet && show_timing))
		goto usage;
	remaining = duration ? duration / interval : -1;
	if (log_path) {
		FILE *log = fopen(log_path, "wx");

		if (!log) {
			perror(log_path);
			return 1;
		}
		if (dup2(fileno(log), STDERR_FILENO) < 0) {
			perror("redirect diagnostics");
			fclose(log);
			return 1;
		}
		if (fclose(log)) {
			perror("close diagnostic stream");
			return 1;
		}
	}
	if (output && !freopen(output, "wx", stdout)) {
		perror(output);
		return 1;
	}

	num_cpus = libbpf_num_possible_cpus();
	if (num_cpus <= 0) {
		fprintf(stderr, "Cannot determine CPU count: %s\n",
			num_cpus < 0 ? strerror(-num_cpus) : "no possible CPUs");
		return 1;
	}

	if (sigaction(SIGINT, &action, NULL) ||
	    sigaction(SIGTERM, &action, NULL)) {
		perror("sigaction");
		return 1;
	}

	values = calloc((size_t)num_cpus, sizeof(*values));
	syscall_values = calloc((size_t)num_cpus, sizeof(*syscall_values));
	if (!values || !syscall_values) {
		perror("calloc");
		goto out;
	}

	skel = observer_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF object\n");
		goto out;
	}
	skel->rodata->target_tgid = pid;
	skel->rodata->threshold_ns = (__u64)alert_us * 1000;
	skel->rodata->stream_events = event_path != NULL;

	err = observer_bpf__load(skel);
	if (err) {
		fprintf(stderr, "Failed to load BPF programs: %s\n",
			strerror(-err));
		goto out;
	}
	if (event_path) {
		events = fopen(event_path, "wx");
		if (!events) {
			perror(event_path);
			goto out;
		}
	}
	if (events || alert_us) {
		ring = ring_buffer__new(bpf_map__fd(skel->maps.events),
					write_event, events, NULL);
		if (!ring) {
			perror("create ring consumer");
			goto out;
		}
	}
	err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to attach BPF programs: %s\n",
			strerror(-err));
		goto out;
	}
	active_metrics = skel->maps.syscall_metrics_a;
	idle_metrics = skel->maps.syscall_metrics_b;
	if (clock_gettime(CLOCK_MONOTONIC, &deadline)) {
		perror("clock_gettime");
		goto out;
	}

	previous_ns = monotonic_ns(&deadline);
	skel->bss->observation_start_ns = previous_ns;
	if (!quiet)
		fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", pid);

	while (!stopping && remaining) {
		const struct bpf_map *completed = active_metrics;
		int next_map_fd = bpf_map__fd(idle_metrics);
		__u64 now_ns;
		struct syscall_stats cur;
		struct syscall_interval delta;

		deadline.tv_sec += interval;
		err = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline,
				     NULL);
		if (stopping)
			break;
		if (err) {
			fprintf(stderr, "Sampling wait failed: %s\n", strerror(err));
			goto out;
		}

		/* The map swap waits for BPF writers to leave the old map. */
		err = bpf_map__update_elem(skel->maps.active_syscall_metrics, &key,
					  sizeof(key), &next_map_fd,
					  sizeof(next_map_fd), 0);
		if (err) {
			if (err == -EINTR && stopping)
				break;
			fprintf(stderr, "Failed to switch syscall metrics map: %s\n",
				strerror(-err));
			goto out;
		}
		active_metrics = idle_metrics;
		idle_metrics = completed;

		err = bpf_map__lookup_elem(
			skel->maps.stats, &key, sizeof(key), values,
			(size_t)num_cpus * sizeof(*values), 0);
		if (err) {
			if (err == -EINTR && stopping)
				break;
			fprintf(stderr, "Failed to read syscall and scheduler stats: %s\n",
				strerror(-err));
			goto out;
		}
		if (clock_gettime(CLOCK_MONOTONIC, &sampled)) {
			perror("clock_gettime");
			goto out;
		}
		now_ns = monotonic_ns(&sampled);
		cur = stats_sum(values, num_cpus, now_ns);
		delta = stats_delta(&cur, &prev, now_ns - previous_ns);
		cur.scheduler.balance_ns = delta.stats.scheduler.balance_ns;
		err = read_syscall_top(completed, syscall_values, num_cpus, &delta.top);
		if (err) {
			if (err == -EINTR && stopping)
				break;
			fprintf(stderr, "Failed to read per-syscall metrics: %s\n",
				strerror(-err));
			goto out;
		}
		if (ring && (ring_buffer__consume(ring) < 0 || (events && fflush(events)))) {
			fprintf(stderr, "Failed to write event stream\n");
			goto out;
		}
		if (print_sample(pid, &delta))
			goto out;
		if (show_timing)
			fprintf(stderr, "elapsed_ns=%llu cpu_delta_ns=%lld\n",
				now_ns - previous_ns,
				cur.scheduler.balance_ns - prev.scheduler.balance_ns);
		previous_ns = now_ns;
		prev = cur;
		if (remaining > 0)
			remaining--;
	}
	ret = 0;

out:
	ring_buffer__free(ring);
	if (events && fclose(events)) {
		perror("close event stream");
		ret = 1;
	}
	observer_bpf__destroy(skel);
	free(syscall_values);
	free(values);
	if (output && fclose(stdout)) {
		perror("close output");
		return 1;
	}
	return ret;

usage:
	fprintf(stderr, "Usage: %s [-a threshold-us] [-e new-events] [-q|-v] [-l new-log] [-i seconds] [-d seconds] [-o new-file] PID\n"
			"Duration must be a multiple of the interval.\n", argv[0]);
	return opt == 'h' ? 0 : 1;
}
