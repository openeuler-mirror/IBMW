# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# See the QDMA component's COPYING file for license terms and warranty disclaimer.

CC ?= cc
CFLAGS += -O2 -std=c11 -Wall -Wextra -Werror -I../include
all: test_npu_lease test_npu_sdk test_npu_frame test_npu_frame_sdk test_npu_latest
test_npu_lease: test_npu_lease.c ../include/qdma_npu_lease.h
	$(CC) $(CFLAGS) -o $@ $<
test_npu_sdk: test_npu_sdk.c ../sdk/qdma_npu.c ../sdk/qdma_npu.h ../include/qdma_npu_uapi.h
	$(CC) $(CFLAGS) -Imock -I../sdk -o $@ $<
test_npu_frame: test_npu_frame.c ../include/qdma_npu_frame.h ../include/qdma_npu_uapi.h ../include/qdma_npu_lease.h
	$(CC) $(CFLAGS) -Imock -o $@ $<

test_npu_frame_sdk: test_npu_frame_sdk.c ../sdk/qdma_npu.c ../sdk/qdma_npu.h ../include/qdma_npu_frame.h ../include/qdma_npu_uapi.h ../include/qdma_npu_lease.h
	$(CC) $(CFLAGS) -Imock -I../sdk -o $@ $<

test_npu_latest: test_npu_latest.c ../include/qdma_npu_frame.h ../include/qdma_npu_lease.h ../include/qdma_npu_uapi.h
	$(CC) $(CFLAGS) -Imock -o $@ $<

test: test_npu_lease test_npu_sdk test_npu_frame test_npu_frame_sdk test_npu_latest
	./test_npu_lease
	./test_npu_sdk
	./test_npu_frame
	./test_npu_frame_sdk
	./test_npu_latest

# Explicit build only; running this requires upload OFF and unused Q0-Q2.
ASCEND_HOME ?= /usr/local/Ascend/ascend-toolkit/latest
hardware-build: npu_hw_lifecycle npu_hw_latest npu_hw_raw3_contract
npu_hw_lifecycle: npu_hw_lifecycle.c ../sdk/qdma_npu.c
	$(CC) $(CFLAGS) -I../sdk -I$(ASCEND_HOME)/include -pthread -o $@ $^ -L$(ASCEND_HOME)/lib64 -lascendcl
npu_hw_latest: npu_hw_latest.c ../sdk/qdma_npu.c
	$(CC) $(CFLAGS) -I../sdk -I$(ASCEND_HOME)/include -pthread -o $@ $^ -L$(ASCEND_HOME)/lib64 -lascendcl
npu_hw_raw3_contract: npu_hw_raw3_contract.c ../sdk/qdma_npu.c
	$(CC) $(CFLAGS) -I../sdk -I$(ASCEND_HOME)/include -pthread -o $@ $^ -L$(ASCEND_HOME)/lib64 -lascendcl
clean:
	rm -f test_npu_lease test_npu_sdk test_npu_frame test_npu_frame_sdk test_npu_latest npu_hw_lifecycle npu_hw_latest npu_hw_raw3_contract
.PHONY: all test clean hardware-build
