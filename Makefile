.DEFAULT_GOAL := build

SOURCES ?= $(wildcard *.c)
USER_SOURCES := $(filter-out %.bpf.c,$(SOURCES))
BPF_SOURCES := $(wildcard *.bpf.c)
BPF_OBJECTS := $(BPF_SOURCES:.bpf.c=.bpf.o)
HEADERS := $(filter-out vmlinux.h,$(wildcard *.h))
BPF_CLANG ?= clang
BPF_LDLIBS := -lbpf -lelf -lz
SUDO ?= $(if $(BPF_OBJECTS),sudo)
COMMON_FLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -pthread
SAN_FLAGS := -O1 -g -fno-omit-frame-pointer

build app: MODE_FLAGS := -O2
asan app-asan: MODE_FLAGS := $(SAN_FLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined
tsan app-tsan: MODE_FLAGS := $(SAN_FLAGS) -fsanitize=thread

ifdef WSL_DISTRO_NAME
# Evita coliziunea dintre ASLR si memoria rezervata de TSan in WSL.
tsan: RUNNER := setarch -R
endif

.PHONY: build asan tsan bpf

bpf: $(BPF_OBJECTS)

%.bpf.o: %.bpf.c vmlinux.h $(HEADERS) Makefile
	$(BPF_CLANG) -O2 -g -target bpf -D__TARGET_ARCH_x86 -I. -c $< -o $@

ifneq ($(strip $(USER_SOURCES)),)
build: app

asan: app-asan
	$(SUDO) ./app-asan $(ARGS)

tsan: app-tsan
	$(SUDO) $(RUNNER) ./app-tsan $(ARGS)

app app-asan app-tsan: $(USER_SOURCES) $(HEADERS) Makefile | $(BPF_OBJECTS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(COMMON_FLAGS) $(MODE_FLAGS) $(USER_SOURCES) $(LDFLAGS) -o $@ $(BPF_LDLIBS) $(LDLIBS)
else
# Verifica antetul in fiecare configuratie pana la adaugarea primei surse.
build asan tsan: $(BPF_OBJECTS)
	@set -eu; tmp=$$(mktemp); trap 'rm -f "$$tmp"' EXIT; \
	printf '%s\n' '#include "utils.h"' 'int main(void) { log_msg("Verificare utils.h (fara surse .c)"); return 0; }' | \
	$(CC) $(CPPFLAGS) $(CFLAGS) $(COMMON_FLAGS) $(MODE_FLAGS) -I. -x c - $(LDFLAGS) -o "$$tmp" $(LDLIBS); \
	$(RUNNER) "$$tmp"
endif
