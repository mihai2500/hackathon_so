#include <sys/syscall.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/types.h>
#include <bpf/bpf.h>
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

static int show_faults;
static int show_rss;
static int capture_stacks;
static int show_io;
static int show_disk;
static unsigned int disk_major, disk_minor;

static int parse_disk(const char *arg)
{
	char *end;
	unsigned long major, minor;

	if (*arg < '0' || *arg > '9')
		return -1;
	errno = 0;
	major = strtoul(arg, &end, 10);
	if (errno || major > 4095 || *end != ':' || end[1] < '0' || end[1] > '9')
		return -1;
	minor = strtoul(end + 1, &end, 10);
	if (errno || *end || minor >= (1U << 20))
		return -1;
	disk_major = (unsigned int)major;
	disk_minor = (unsigned int)minor;
	return 0;
}

static int slow_limit;

struct event_sink {
	FILE *file;
	struct slow_calls slowest;
};

static int all_types;
static int alert_us;

static int write_stack(FILE *file, const struct observer_stack_record *stack)
{
	const struct trace_event_record *call = &stack->call;
	int frames;

	if (!file || stack->bytes > (__s64)sizeof(stack->ips))
		return -EINVAL;
	frames = stack->bytes > 0 ? stack->bytes / sizeof(stack->ips[0]) : 0;
	if (fprintf(file, "{\"event\":\"user_stack\",\"pid\":%u,\"tid\":%u,"
			  "\"time_ns\":%llu,\"id\":%u,\"duration_ns\":%llu,"
			  "\"stack_error\":%lld,\"ips\":[",
		    call->tgid, call->tid, call->time_ns, call->nr,
		    call->duration_ns, stack->bytes < 0 ? stack->bytes : 0) < 0)
		return -EIO;
	for (int i = 0; i < frames; i++)
		if (fprintf(file, "%s\"0x%llx\"", i ? "," : "", stack->ips[i]) < 0)
			return -EIO;
	return fputs("]}\n", file) == EOF ? -EIO : 0;
}

static int write_event(void *ctx, void *data, size_t size)
{
	const struct trace_event_record *event = data;
	struct event_sink *sink = ctx;
	FILE *file = sink->file;

	if (size == sizeof(struct observer_stack_record) && event->kind == EVENT_USER_STACK)
		return write_stack(file, data);
	if (size != sizeof(*event))
		return -EINVAL;
	if (event->kind == EVENT_SYSCALL && slow_limit)
		slow_add(&sink->slowest, event, (size_t)slow_limit);
	if (event->kind == EVENT_SYSCALL && alert_us &&
	    event->duration_ns >= (__u64)alert_us * 1000) {
		char delay[32] = "unknown";

		if (event->run_delay_ns != ~0ULL)
			snprintf(delay, sizeof(delay), "%llu", event->run_delay_ns);
		if (fprintf(stderr, "slow syscall=%s id=%u pid=%u tid=%u duration_us=%llu "
				    "run_delay_ns=%s\n",
			    syscall_name(event->nr), event->nr, event->tgid, event->tid,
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
	if (fprintf(file, "{\"event\":\"syscall\",\"pid\":%u,\"tid\":%u,\"time_ns\":%llu,"
			  "\"id\":%u,\"duration_ns\":%llu}\n",
		    event->tgid, event->tid, event->time_ns, event->nr, event->duration_ns) < 0)
		return -EIO;
	return 0;
}

static int print_sample(pid_t pid, const struct syscall_interval *delta)
{
	/* Single-threaded output, bounded even with every syscall and FD present. */
	static char line[32768 + SYSCALL_NR_LIMIT * 192];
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
			    struct syscall_top *top, struct syscall_metrics *by_id)
{
	__u32 id;
	int err;

	if (by_id)
		memset(by_id, 0, SYSCALL_NR_LIMIT * sizeof(*by_id));
	/* Each interval starts empty, so retired counters are zero-based deltas. */
	while (!(err = bpf_map__get_next_key(completed, NULL, &id, sizeof(id)))) {
		struct syscall_metrics total;

		err = bpf_map__lookup_and_delete_elem(
			completed, &id, sizeof(id), values,
			(size_t)num_cpus * sizeof(*values), 0);
		if (err)
			return err;
		total = syscall_metrics_sum(values, num_cpus);
		if (by_id && id < SYSCALL_NR_LIMIT)
			by_id[id] = total;
		stats_top_add(top, id, &total);
	}
	return err == -ENOENT ? 0 : err;
}

#define MAX_TARGETS 8

struct target {
	pid_t pid;
	struct observer_bpf *skel;
	struct ring_buffer *ring;
	const struct bpf_map *active, *idle;
	struct syscall_metrics *by_id;
	struct event_sink sink;
	struct io_table previous_io;
	struct syscall_stats prev;
	__u64 previous_ns;
};

/* These native calls return byte counts, unlike sendmmsg and recvmmsg. */
static const __u8 io_kinds[SYSCALL_NR_LIMIT] = {
	[SYS_read] = IO_READ, [SYS_readv] = IO_READ, [SYS_pread64] = IO_READ,
	[SYS_preadv] = IO_READ, [SYS_preadv2] = IO_READ,
	[SYS_recvfrom] = IO_READ, [SYS_recvmsg] = IO_READ,
	[SYS_write] = IO_WRITE, [SYS_writev] = IO_WRITE, [SYS_pwrite64] = IO_WRITE,
	[SYS_pwritev] = IO_WRITE, [SYS_pwritev2] = IO_WRITE,
	[SYS_sendto] = IO_WRITE, [SYS_sendmsg] = IO_WRITE,
};

/* Keys are never removed, so a descriptor retains one cumulative baseline. */
static int read_descriptors(struct target *target, struct io_table *interval,
			    struct transfer_counts *slots, int cpus)
{
	const struct bpf_map *map = target->skel->maps.transfers;
	int fd, last, err;
	const int *cursor = NULL;

	while (!(err = bpf_map__get_next_key(map, cursor, &fd, sizeof(fd)))) {
		struct transfer_counts total = {0};

		err = bpf_map__lookup_elem(map, &fd, sizeof(fd), slots,
					   (size_t)cpus * sizeof(*slots), 0);
		if (err)
			return err;
		for (int i = 0; i < cpus; i++)
			io_add(&total, &slots[i]);
		if (io_update(&target->previous_io, interval, fd, total))
			return -EOVERFLOW;
		last = fd;
		cursor = &last;
	}
	return err == -ENOENT ? 0 : err;
}

static int attach_target(struct target *target, FILE *events)
{
	struct observer_bpf *skel;
	int err;

	if (all_types) {
		target->by_id = calloc(SYSCALL_NR_LIMIT, sizeof(*target->by_id));
		if (!target->by_id) {
			perror("allocate per-syscall table");
			return -1;
		}
	}
	skel = target->skel = observer_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF object\n");
		return -1;
	}
	skel->rodata->want_io = show_io;
	if (show_io)
		memcpy(skel->rodata->io_direction, io_kinds, sizeof(io_kinds));
	skel->rodata->target_tgid = target->pid;
	skel->rodata->want_stacks = capture_stacks;
	skel->rodata->threshold_ns = (__u64)alert_us * 1000;
	skel->rodata->stream_events = events != NULL;
	skel->rodata->rank_calls = slow_limit != 0;

	skel->rodata->disk_major = disk_major;
	skel->rodata->disk_minor = disk_minor;
	if (!show_disk &&
	    (bpf_program__set_autoload(skel->progs.on_bio_queue, false) ||
	     bpf_program__set_autoload(skel->progs.on_bio_done, false) ||
	     bpf_program__set_autoload(skel->progs.on_issue, false) ||
	     bpf_program__set_autoload(skel->progs.on_requeue, false) ||
	     bpf_program__set_autoload(skel->progs.on_complete, false))) {
		fprintf(stderr, "Cannot disable block probes\n");
		return -1;
	}
	if (!show_rss && bpf_program__set_autoload(skel->progs.rss_snapshot, false)) {
		fprintf(stderr, "Cannot disable RSS iterator\n");
		return -1;
	}
	if (!show_faults &&
	    (bpf_program__set_autoload(skel->progs.fault_enter, false) ||
	     bpf_program__set_autoload(skel->progs.fault_exit, false))) {
		fprintf(stderr, "Cannot disable fault probes\n");
		return -1;
	}
	err = observer_bpf__load(skel);
	if (err) {
		fprintf(stderr, "Failed to load BPF programs: %s\n",
			strerror(-err));
		return -1;
	}
	if (events || alert_us || slow_limit) {
		target->sink.file = events;
		target->ring = ring_buffer__new(bpf_map__fd(skel->maps.events),
					write_event, &target->sink, NULL);
		if (!target->ring) {
			perror("create ring consumer");
			return -1;
		}
	}
	err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to attach BPF programs: %s\n",
			strerror(-err));
		return -1;
	}
	target->active = skel->maps.syscall_metrics_a;
	target->idle = skel->maps.syscall_metrics_b;
	return 0;
}

static int read_rss(const struct observer_bpf *skel, struct syscall_interval *delta)
{
	long page_size = sysconf(_SC_PAGESIZE);
	__u64 pages;
	size_t used = 0;
	int fd;

	if (page_size <= 0)
		return -1;
	fd = bpf_iter_create(bpf_link__fd(skel->links.rss_snapshot));
	if (fd < 0)
		return -1;
	while (used < sizeof(pages)) {
		ssize_t n = read(fd, (char *)&pages + used, sizeof(pages) - used);

		if (n < 0) {
			int saved = errno;

			if (saved == EINTR && !stopping)
				continue;
			close(fd);
			errno = saved;
			return -1;
		}
		if (!n)
			break;
		used += (size_t)n;
	}
	if (close(fd))
		return -1;
	delta->show_rss = 1;
	if (!used)
		return 0;
	if (used != sizeof(pages) || pages > ULLONG_MAX / (unsigned long)page_size) {
		errno = EOVERFLOW;
		return -1;
	}
	delta->rss_available = 1;
	delta->rss_bytes = pages * (unsigned long)page_size;
	return 0;
}

static int sample_target(struct target *target, struct syscall_stats *values,
			 struct syscall_metrics *syscall_values, int num_cpus,
			 FILE *events, int show_timing, int tag_timing,
			 struct transfer_counts *io_slots)
{
	struct observer_bpf *skel = target->skel;
	struct ring_buffer *ring = target->ring;
	const __u32 key = 0;
	struct timespec sampled;
	int err;
	const struct bpf_map *completed = target->active;
	int next_map_fd = bpf_map__fd(target->idle);
	__u64 now_ns;
	struct syscall_stats cur;
	struct io_table io = {0};
	struct syscall_interval delta;

	/* The map swap waits for BPF writers to leave the old map. */
	err = bpf_map__update_elem(skel->maps.active_syscall_metrics, &key,
				  sizeof(key), &next_map_fd,
				  sizeof(next_map_fd), 0);
	if (err) {
		if (err == -EINTR && stopping)
			return 0;
		fprintf(stderr, "Failed to switch syscall metrics map: %s\n",
			strerror(-err));
		return -1;
	}
	target->active = target->idle;
	target->idle = completed;

	err = bpf_map__lookup_elem(
		skel->maps.stats, &key, sizeof(key), values,
		(size_t)num_cpus * sizeof(*values), 0);
	if (err) {
		if (err == -EINTR && stopping)
			return 0;
		fprintf(stderr, "Failed to read syscall and scheduler stats: %s\n",
			strerror(-err));
		return -1;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &sampled)) {
		perror("clock_gettime");
		return -1;
	}
	now_ns = monotonic_ns(&sampled);
	cur = stats_sum(values, num_cpus, now_ns);
	delta = stats_delta(&cur, &target->prev, now_ns - target->previous_ns);
	cur.scheduler.balance_ns = delta.stats.scheduler.balance_ns;
	delta.by_id = target->by_id;
	err = read_syscall_top(completed, syscall_values, num_cpus,
			       &delta.top, target->by_id);
	if (err) {
		if (err == -EINTR && stopping)
			return 0;
		fprintf(stderr, "Failed to read per-syscall metrics: %s\n",
			strerror(-err));
		return -1;
	}
	if (slow_limit) {
		target->sink.slowest.used = 0;
		delta.slowest = &target->sink.slowest;
	}
	if (ring && (ring_buffer__consume(ring) < 0 || (events && fflush(events)))) {
		fprintf(stderr, "Failed to write event stream\n");
		return -1;
	}
	if (show_rss && read_rss(skel, &delta)) {
		if (errno == EINTR && stopping)
			return 0;
		perror("read RSS iterator");
		return -1;
	}
	if (show_io) {
		err = read_descriptors(target, &io, io_slots, num_cpus);
		if (err) {
			fprintf(stderr, "Read descriptor counters: %s\n", strerror(-err));
			return -1;
		}
		delta.io = &io;
	}
	delta.show_disk = show_disk;
	delta.disk_major = disk_major;
	delta.disk_minor = disk_minor;
	delta.show_faults = show_faults;
	if (print_sample(target->pid, &delta))
		return -1;
	if (show_timing) {
		if (tag_timing)
			fprintf(stderr, "pid=%d ", target->pid);
		fprintf(stderr, "elapsed_ns=%llu cpu_delta_ns=%lld\n",
			now_ns - target->previous_ns,
			cur.scheduler.balance_ns - target->prev.scheduler.balance_ns);
	}
	target->previous_ns = now_ns;
	target->prev = cur;
	return 0;
}

int main(int argc, char **argv)
{
	const struct sigaction action = {.sa_handler = on_signal};
	struct target targets[MAX_TARGETS] = {0};
	struct transfer_counts *io_slots = NULL;
	struct syscall_stats *values = NULL;
	struct syscall_metrics *syscall_values = NULL;
	struct timespec deadline;
	int show_timing = getenv("OBSERVER_TIMING") != NULL;
	int quiet = 0;
	const char *log_path = NULL;
	int ret = 1;
	int num_cpus;
	int count, err;

	int interval = 1, duration = 0, opt;
	const char *output = NULL, *event_path = NULL;
	FILE *events = NULL;
	long remaining;

	while ((opt = getopt(argc, argv, "n:B:FRsIpi:d:o:l:e:a:qvh")) != -1) {
		switch (opt) {
		case 'F':
			show_faults = 1;
			break;
		case 'R':
			show_rss = 1;
			break;
		case 's':
			capture_stacks = 1;
			break;
		case 'I':
			show_io = 1;
			break;
		case 'n':
			if (parse_positive(optarg, &slow_limit) ||
			    slow_limit > SLOW_CALL_LIMIT)
				goto usage;
			break;
		case 'B':
			if (parse_disk(optarg))
				goto usage;
			show_disk = 1;
			break;
		case 'p':
			all_types = 1;
			break;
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
	count = argc - optind;
	if (capture_stacks && (!event_path || !alert_us))
		goto usage;
	if (count < 1 || count > MAX_TARGETS || duration % interval ||
	    (quiet && show_timing))
		goto usage;
	for (int i = 0; i < count; i++) {
		if (parse_positive(argv[optind + i], &targets[i].pid))
			goto usage;
		for (int j = 0; j < i; j++)
			if (targets[j].pid == targets[i].pid)
				goto usage;
	}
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
	if (show_io)
		io_slots = calloc((size_t)num_cpus, sizeof(*io_slots));
	if (!values || !syscall_values || (show_io && !io_slots)) {
		perror("calloc");
		goto out;
	}

	if (event_path) {
		/* User instruction pointers should be visible only to the caller. */
		mode_t mask = umask(0077);

		events = fopen(event_path, "wx");
		umask(mask);
		if (!events) {
			perror(event_path);
			goto out;
		}
	}
	for (int i = 0; i < count; i++)
		if (attach_target(&targets[i], events))
			goto out;
	if (clock_gettime(CLOCK_MONOTONIC, &deadline)) {
		perror("clock_gettime");
		goto out;
	}
	for (int i = 0; i < count; i++) {
		struct target *target = &targets[i];

		target->previous_ns = monotonic_ns(&deadline);
		target->skel->bss->observation_start_ns = target->previous_ns;
		if (!quiet)
			fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", target->pid);
	}

	while (!stopping && remaining) {
		deadline.tv_sec += interval;
		err = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline,
				     NULL);
		if (stopping)
			break;
		if (err) {
			fprintf(stderr, "Sampling wait failed: %s\n", strerror(err));
			goto out;
		}

		for (int i = 0; i < count && !stopping; i++) {
			if (sample_target(&targets[i], values, syscall_values,
					  num_cpus, events, show_timing, count > 1,
					  io_slots))
				goto out;
		}
		if (remaining > 0)
			remaining--;
	}
	ret = 0;

out:
	for (int i = 0; i < count; i++) {
		free(targets[i].by_id);
		ring_buffer__free(targets[i].ring);
		observer_bpf__destroy(targets[i].skel);
	}
	if (events && fclose(events)) {
		perror("close event stream");
		ret = 1;
	}
	free(io_slots);
	free(syscall_values);
	free(values);
	if (output && fclose(stdout)) {
		perror("close output");
		return 1;
	}
	return ret;

usage:
	fprintf(stderr, "Usage: %s [-n 1..16] [-B major:minor] [-F] [-R] [-s] [-I] [-p] [-a threshold-us] [-e new-events] [-q|-v] [-l new-log] [-i seconds] [-d seconds] [-o new-file] PID [PID ...]\n"
			"User stacks (-s) require -a and -e.\n"
			"Duration must be a multiple of the interval.\n", argv[0]);
	return opt == 'h' ? 0 : 1;
}
