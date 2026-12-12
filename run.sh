#!/usr/bin/env bash
# Build once, then keep every invocation separate from the submitted evidence.
set -euo pipefail
cd "$(dirname "$0")"
usage() {
	echo "Usage: $0 <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer] | --all" >&2
	exit 2
}

if [[ ${1:-} == --all && $# == 1 ]]; then
	plots=${PLOT_PYTHON:-$HOME/.venvs/ebpf-plots/bin/python3}
	[[ -x $plots ]] || plots=python3
	"$plots" -c 'import matplotlib'
else
	[[ $# -ge 2 && $# -le 3 ]] || usage
	[[ $1 =~ ^(market-data|cpu-intensive|io-intensive)$ ]] || usage
	[[ $2 =~ ^(shm|unix|net)$ ]] || usage
	[[ ${3-consumer} =~ ^(consumer|producer)$ ]] || usage
fi

bazel=${BAZEL:-$HOME/.local/bin/bazel}
[[ -x $bazel ]] || bazel=bazel
"$bazel" build --repo_env=CC=clang --copt=-O3 --copt=-march=native //... >&2

priv=(sudo)
if (( EUID == 0 )); then
	priv=()
elif [[ -n ${WSL_DISTRO_NAME:-} ]] && command -v wsl.exe >/dev/null; then
	priv=(wsl.exe -d "$WSL_DISTRO_NAME" -u root --exec)
else
	sudo -v
fi
mkdir -p runs
out=$(mktemp -d "$PWD/runs/run-XXXXXXXX")
echo "Output directory: $out" >&2

capture() {
	local file="$4/$1-$2-$3.json"
	echo "Capturing $1 $2 $3" >&2
	"${priv[@]}" python3 -IB tools/capture.py "$1" "$2" "$3" "$EUID" "$(id -g)" >"$file.partial"
	mv "$file.partial" "$file"
	echo "Saved $file ($(wc -l <"$file") samples)" >&2
}

if [[ $1 != --all ]]; then
	capture "$1" "$2" "${3:-consumer}" "$out"
else
	mkdir "$out"/{bonus,experiments,figures}
	for work in market-data cpu-intensive io-intensive; do
		for ipc in shm unix net; do
			for role in producer consumer; do
				capture "$work" "$ipc" "$role" "$out"
			done
		done
	done
	for role in producer consumer; do
		capture io-intensive shm "$role" "$out/bonus"
	done
	for test in compare burst extended overhead scheduler; do
		case $test in
		compare|overhead) ext=json ;;
		*) ext=jsonl ;;
		esac
		cmd=(observer/experiments.py "$test")
		[[ $test != scheduler ]] || cmd=(observer/scheduler_demo.py)
		file="$out/experiments/$test.$ext"
		"${priv[@]}" python3 -B "${cmd[@]}" >"$file.partial"
		mv "$file.partial" "$file"
	done
	"$plots" tools/plot_results.py --input "$out" --output "$out/figures" >"$out/audit.txt"
	(
		root=$PWD
		cd "$out/experiments"
		"$plots" "$root/bench.py" "python3 \"$root/tools/thread_work.py\" {threads}" >thread-times.txt
		mv benchmark.png ../figures/thread-scaling.png
	)
fi
echo "$out"
