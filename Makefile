.DEFAULT_GOAL := build

SOURCES ?= $(wildcard *.c)
HEADERS := $(wildcard *.h)
COMMON_FLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -pthread
SAN_FLAGS := -O1 -g -fno-omit-frame-pointer

build app: MODE_FLAGS := -O2
asan app-asan: MODE_FLAGS := $(SAN_FLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined
tsan app-tsan: MODE_FLAGS := $(SAN_FLAGS) -fsanitize=thread

ifdef WSL_DISTRO_NAME
# Evita coliziunea dintre ASLR si memoria rezervata de TSan in WSL.
tsan: RUNNER := setarch -R
endif

.PHONY: build asan tsan

ifneq ($(strip $(SOURCES)),)
build: app

asan: app-asan
	./app-asan $(ARGS)

tsan: app-tsan
	$(RUNNER) ./app-tsan $(ARGS)

app app-asan app-tsan: $(SOURCES) $(HEADERS) Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) $(COMMON_FLAGS) $(MODE_FLAGS) $(SOURCES) $(LDFLAGS) -o $@ $(LDLIBS)
else
# Verifica antetul in fiecare configuratie pana la adaugarea primei surse.
build asan tsan:
	@set -eu; tmp=$$(mktemp); trap 'rm -f "$$tmp"' EXIT; \
	printf '%s\n' '#include "utils.h"' 'int main(void) { log_msg("Verificare utils.h (fara surse .c)"); return 0; }' | \
	$(CC) $(CPPFLAGS) $(CFLAGS) $(COMMON_FLAGS) $(MODE_FLAGS) -I. -x c - $(LDFLAGS) -o "$$tmp" $(LDLIBS); \
	$(RUNNER) "$$tmp"
endif
