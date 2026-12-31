#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
cc -O2 -o /tmp/ef_host_test tools/ef_host_test.c && /tmp/ef_host_test
