"""af_probe: try socket() for several address families, one line each.

Run by tests/interface/sandbox_check.sh in a unit that has ONLY the
deployed unit's RestrictAddressFamilies= lines (and
SystemCallArchitectures=native), so the result shows that setting on its
own: EAFNOSUPPORT (97) means RestrictAddressFamilies= blocked the call.
`systemctl show` prints "RestrictAddressFamilies=" both for "none" and for
no restriction, so only this behaviour proves the setting is in force.
"""
import errno
import os
import socket

FAMILIES = (("AF_UNIX", socket.AF_UNIX, socket.SOCK_STREAM),
            ("AF_INET", socket.AF_INET, socket.SOCK_STREAM),
            ("AF_INET6", socket.AF_INET6, socket.SOCK_STREAM),
            ("AF_NETLINK", socket.AF_NETLINK, socket.SOCK_RAW))

for name, family, kind in FAMILIES:
    try:
        socket.socket(family, kind).close()
        print(f"deny:af_{name} ALLOWED")
    except OSError as e:
        print(f"deny:af_{name} BLOCKED errno={e.errno} "
              f"({errno.errorcode.get(e.errno, '?')}: {os.strerror(e.errno)})")

# Information only: the manual says RestrictAddressFamilies= does not cover
# socketpair(); in the full sandbox the syscall filter blocks it instead.
try:
    a, b = socket.socketpair()
    a.close()
    b.close()
    print("info:socketpair ALLOWED (not covered by RestrictAddressFamilies=)")
except OSError as e:
    print(f"info:socketpair BLOCKED errno={e.errno} ({os.strerror(e.errno)})")
