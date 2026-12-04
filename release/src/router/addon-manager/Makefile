# Add-on manager daemon + CLI.
#
# Router build: included from release/src/router/Makefile after common.mak.
# Host test:  make -C release/src/router/addon-manager host-test
#
# The host target deliberately avoids router headers and links the in-tree
# jansson 2.7 sources so it also works in a plain gcc container.

HOST_BUILD := $(if $(filter host-test host-clean,$(MAKECMDGOALS)),1,0)

ifeq ($(HOST_BUILD),1)

CC ?= gcc
HOST_DIR := host
HOST_CFLAGS := -std=c99 -O2 -g -Wall -Wextra -Wno-unused-parameter \
	-D_GNU_SOURCE -DADDON_HOST_TEST -I. -I$(HOST_DIR) \
	-I../jansson-2.7/src
HOST_LDLIBS := -lcrypto -lcrypt -lz -lm -lpthread
JANSSON_DIR := ../jansson-2.7/src
JANSSON_SRCS := $(wildcard $(JANSSON_DIR)/*.c)
JANSSON_OBJS := $(patsubst $(JANSSON_DIR)/%.c,$(HOST_DIR)/jansson-%.o,$(JANSSON_SRCS))
CORE_SRCS := util.c verify.c state.c index.c archive.c manifest.c journal.c \
	opkg.c service.c hooks.c firewall.c dns.c audit.c net.c client.c \
	http_adapter.c reauth.c revocation.c api.c daemon.c
CORE_OBJS := $(patsubst %.c,$(HOST_DIR)/%.o,$(CORE_SRCS))
TEST_SRC := ../../../../tests/addons/backend/test_backend.c
TEST_BIN := $(HOST_DIR)/test_backend

.PHONY: host-test host-clean all install clean

$(HOST_DIR):
	@mkdir -p $(HOST_DIR)

$(HOST_DIR)/jansson_config.h: $(JANSSON_DIR)/jansson_config.h.in | $(HOST_DIR)
	@sed -e 's/@json_inline@/inline/g' \
	     -e 's/@json_have_long_long@/1/g' \
	     -e 's/@json_have_localeconv@/1/g' $< > $@

$(HOST_DIR)/jansson-%.o: $(JANSSON_DIR)/%.c $(HOST_DIR)/jansson_config.h | $(HOST_DIR)
	$(CC) $(HOST_CFLAGS) -DHAVE_STDINT_H=1 -DHAVE_STDLIB_H=1 \
		-DHAVE_STRING_H=1 -DHAVE_UNISTD_H=1 -DHAVE_FCNTL_H=1 \
		-DHAVE_SYS_STAT_H=1 -DHAVE_SYS_TIME_H=1 -DHAVE_SYS_TYPES_H=1 \
		-DHAVE_GETTIMEOFDAY=1 -DHAVE_GETPID=1 -DHAVE_OPEN=1 \
		-DHAVE_CLOSE=1 -DHAVE_READ=1 -DHAVE_SCHED_YIELD=1 \
		-c $< -o $@

$(HOST_DIR)/%.o: %.c $(HOST_DIR)/jansson_config.h | $(HOST_DIR)
	$(CC) $(HOST_CFLAGS) -c $< -o $@

$(HOST_DIR)/main.o: main.c $(HOST_DIR)/jansson_config.h | $(HOST_DIR)
	$(CC) $(HOST_CFLAGS) -c $< -o $@

$(TEST_BIN): $(TEST_SRC) $(CORE_OBJS) $(JANSSON_OBJS) | $(HOST_DIR)
	$(CC) $(HOST_CFLAGS) -I../../../../tests/addons/backend \
		$(TEST_SRC) $(CORE_OBJS) $(JANSSON_OBJS) $(HOST_LDLIBS) -o $@

$(HOST_DIR)/addon-manager: $(HOST_DIR)/main.o $(CORE_OBJS) $(JANSSON_OBJS) | $(HOST_DIR)
	$(CC) $(HOST_CFLAGS) $(HOST_DIR)/main.o $(CORE_OBJS) $(JANSSON_OBJS) \
		$(HOST_LDLIBS) -o $@

host-test: $(TEST_BIN) $(HOST_DIR)/addon-manager
	@$(TEST_BIN)

host-clean:
	rm -rf $(HOST_DIR)

all install clean:
	@echo "host build only; use the router Makefile for $@"

else

include ../common.mak

CFLAGS += -Os -Wall -Wno-unused-parameter -I. -I$(TOP)/jansson-2.7/src -I$(TOP)/zlib
ifeq ($(RTCONFIG_OPENSSL11),y)
CFLAGS += -I$(TOP)/openssl-1.1/include
OPENSSL_LIB := $(TOP)/openssl-1.1
else ifeq ($(RTCONFIG_OPENSSL35),y)
CFLAGS += -I$(TOP)/openssl-3.5/include
OPENSSL_LIB := $(TOP)/openssl-3.5
else ifeq ($(RTCONFIG_OPENSSL10),y)
CFLAGS += -I$(TOP)/openssl-1.0/include
OPENSSL_LIB := $(TOP)/openssl-1.0
else
CFLAGS += -I$(TOP)/openssl/include
OPENSSL_LIB := $(TOP)/openssl
endif

OBJS := util.o verify.o state.o index.o archive.o manifest.o journal.o \
	opkg.o service.o hooks.o firewall.o dns.o audit.o net.o client.o \
	reauth.o revocation.o api.o daemon.o main.o

LIBS := -L$(TOP)/jansson-2.7/src/.libs -ljansson \
	-L$(OPENSSL_LIB) -lcrypto -lcrypt -L$(TOP)/zlib -lz

CLIENT_OBJS := util.o verify.o client.o http_adapter.o

all: addon-manager libaddonsclient.a

libaddonsclient.a: $(CLIENT_OBJS)
	@echo " [addon-manager] AR $@"
	$(AR) rcs $@ $(CLIENT_OBJS)

addon-manager: $(OBJS)
	@echo " [addon-manager] LD $@"
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

install: all
	@echo " [addon-manager] Installing to $(INSTALLDIR)"
	install -D -m 0500 addon-manager $(INSTALLDIR)/usr/sbin/addon-manager
	ln -sf addon-manager $(INSTALLDIR)/usr/sbin/addon-managerd

clean:
	rm -f addon-manager libaddonsclient.a *.o .*.depend

%.o: %.c
	@echo " [addon-manager] CC $@"
	@$(CC) $(CFLAGS) -o $@ -c $<

endif
