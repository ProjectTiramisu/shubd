# SPDX-License-Identifier: BSD-2-Clause
CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
TEST_PATCH ?= $(wildcard binary/bcm4773-sensorhub-dream.patch)

PREFIX ?= /usr/local

.PHONY: all check clean install
all: shubd

shubd: shubd.c shub-protocol.c shub-protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -std=c11 -o $@ shubd.c shub-protocol.c $(LDLIBS)

check: tests/shub-protocol-test
	./tests/shub-protocol-test $(if $(TEST_PATCH),"$(TEST_PATCH)")

tests/shub-protocol-test: tests/shub-protocol-test.c shub-protocol.c shub-protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -std=c11 -I. -o $@ tests/shub-protocol-test.c shub-protocol.c $(LDLIBS)

install: shubd
	install -Dm755 shubd $(DESTDIR)$(PREFIX)/sbin/shubd

clean:
	$(RM) shubd tests/shub-protocol-test
