#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Test-only controlling-PTY acquisition, after exec (no threaded preexec_fn)."""
import os
import sys

if __name__ == '__main__':
    assert sys.argv[1].startswith('/dev/pts/') and os.path.isabs(sys.argv[2])
    tty = os.open(sys.argv[1], os.O_RDWR | os.O_CLOEXEC)
    assert os.tcgetpgrp(tty) == os.getpgrp()
    os.close(tty)
    os.execv(sys.argv[2], sys.argv[2:])
