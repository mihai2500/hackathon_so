# Submission archive

Download [ebpf-observer.tar.gz](ebpf-observer.tar.gz) and extract it on Linux. It contains the tracked project tree from revision `940b8a1`, including the existing report and all submitted evidence. It excludes local build links, private notes and scratch runs. Follow the [Linux setup instructions](../README.md#build-and-test-on-linux) before launching.

```bash
sha256sum -c SHA256SUMS
tar -xzf ebpf-observer.tar.gz
cd ebpf-observer
(cd results && sha256sum --quiet -c SHA256SUMS)
./run.sh io-intensive shm consumer
```

A clean extraction on Ubuntu 24.04 under WSL2 built all 33 targets, recorded 15 samples and passed the evidence checksums before and after the run. The course VM still needs verification.
