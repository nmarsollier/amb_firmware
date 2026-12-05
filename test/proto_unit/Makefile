# PROTO01 AMB protocol unit tests — pure CSV framing/parsing/serialization,
# plus dispatch/handshake/session/idempotency over the real proto layer with
# stubbed ESP/CDC.  No ESP-IDF, no hardware.
#
#   make test   compile with the host C compiler and run both suites.

CC      ?= cc
ROOT    := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))../..
PROTO   := $(ROOT)/main/proto
STUBS   := stubs

CFLAGS  := -std=c11 -O2 -Wall -Wextra \
           -I$(STUBS) -I$(ROOT)/main -I$(PROTO) \
           -I$(ROOT)/main/config -I$(ROOT)/main/environment \
           -I$(ROOT)/main/vibration -I$(ROOT)/main/sht31

# Pure core (framing + parse + serialize).  Reused verbatim from MOUNT, with
# the AMB constants and the mount result-code mapping removed.
PURE_SRCS := $(PROTO)/proto_line.c $(PROTO)/proto_csv.c

# Dispatch/handlers/session/frame, linked against the ESP/CDC + sensor stubs.
DISPATCH_SRCS := $(PURE_SRCS) \
                 $(PROTO)/proto_session.c $(PROTO)/proto_dispatch.c \
                 $(PROTO)/proto_frame.c \
                 $(PROTO)/proto_state.c $(PROTO)/proto_action.c \
                 stubs.c

.PHONY: test clean

test: test_proto test_dispatch
	./test_proto
	./test_dispatch

test_proto: test_proto.c $(PURE_SRCS) $(PROTO)/proto_line.h $(PROTO)/proto_csv.h
	$(CC) $(CFLAGS) test_proto.c $(PURE_SRCS) -lm -o $@

test_dispatch: test_dispatch.c $(DISPATCH_SRCS) $(PROTO)/proto_internal.h
	$(CC) $(CFLAGS) test_dispatch.c $(DISPATCH_SRCS) -lm -o $@

clean:
	rm -f test_proto test_dispatch
