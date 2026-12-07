# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# See the QDMA component's COPYING file for license terms and warranty disclaimer.

CC ?= cc
AR ?= ar
ASCEND_HOME ?= /usr/local/Ascend/ascend-toolkit/latest
CPPFLAGS += -I../include -I$(ASCEND_HOME)/include
CFLAGS += -O2 -std=c11 -Wall -Wextra -Werror -fPIC
all: libqdma_npu.a
libqdma_npu.a: qdma_npu.o
	$(AR) rcs $@ $^
qdma_npu.o: qdma_npu.h ../include/qdma_npu_uapi.h ../include/qdma_npu_layout.h
clean:
	rm -f qdma_npu.o libqdma_npu.a
.PHONY: all clean
