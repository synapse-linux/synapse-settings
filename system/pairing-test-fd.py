#!/usr/bin/python3
# SPDX-License-Identifier: MIT
"""Test-only post-exec fd mapper: avoids unsafe preexec_fn with a threaded Gio fixture."""
import os
import sys

if __name__ == '__main__':
    fd = int(sys.argv[1])
    assert fd >= 3 and os.path.isabs(sys.argv[2])
    os.dup2(fd, 3, inheritable=True)
    if fd != 3:
        os.close(fd)
    os.execv(sys.argv[2], sys.argv[2:])
