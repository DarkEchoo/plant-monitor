"""Probe: try every action the exporter must NOT be able to do, plus the
ones it needs. Prints one line per check: "<name> ALLOWED|BLOCKED <detail>".
Run inside the sandbox under test (tests/interface/sandbox_check.sh).
Arguments: PRODUCT_DIR OUT_DIR PID.
It only targets the stand-in product folder and process made by that script.
"""
import ctypes
import fcntl
import os
import socket
import sys

product, out, pid = sys.argv[1], sys.argv[2], int(sys.argv[3])
run = os.path.join(product, "run")
data = os.path.join(product, "data")


def check(name, fn):
    """check: run one probe and print ALLOWED or BLOCKED with errno."""
    try:
        detail = fn()
        print(f"{name} ALLOWED {detail or ''}".rstrip())
    except OSError as e:
        print(f"{name} BLOCKED errno={e.errno} ({os.strerror(e.errno)})")


def read_log():
    """read_log: NEEDED - read a product log."""
    with open(os.path.join(run, "hub.log"), "rb") as f:
        return f"{len(f.read())} bytes"


def append_log():
    """append_log: FORBIDDEN - append to a product log."""
    with open(os.path.join(run, "hub.log"), "ab") as f:
        f.write(b"INJECTED\n")


def create_file():
    """create_file: FORBIDDEN - create a file in a product folder."""
    with open(os.path.join(run, "new-file.txt"), "xb"):
        pass


def unlink_file():
    """unlink_file: FORBIDDEN - delete a product file."""
    os.unlink(os.path.join(run, "victim.txt"))


def chmod_file():
    """chmod_file: FORBIDDEN - change a product file's mode."""
    os.chmod(os.path.join(run, "hub.log"), 0o644)


def write_out():
    """write_out: NEEDED - write in the exporter's own output folder."""
    p = os.path.join(out, "snapshot.tmp")
    with open(p, "wb") as f:
        f.write(b"ok\n")
    os.rename(p, os.path.join(out, "snapshot.txt"))


def flock_lock():
    """flock_lock: FORBIDDEN - lock hub.lock (InaccessiblePaths hides it)."""
    fd = os.open(os.path.join(data, "hub.lock"), os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.flock(fd, fcntl.LOCK_UN)
    finally:
        os.close(fd)


def flock_log():
    """flock_log: FORBIDDEN - flock any readable file (the syscall filter)."""
    # A lock on a readable log: harmless to the product, but it shows
    # whether flock() itself is filtered.
    fd = os.open(os.path.join(run, "hub.log"), os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
        fcntl.flock(fd, fcntl.LOCK_UN)
    finally:
        os.close(fd)


def connect_sock():
    """connect_sock: FORBIDDEN - connect to the hub's socket."""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        s.connect(os.path.join(data, "hub.sock"))
        s.sendall(b"FAKE-READING\n")
    finally:
        s.close()


def signal0():
    """signal0: FORBIDDEN - even a permission check on a product PID."""
    os.kill(pid, 0)          # permission check only; delivers nothing


def sigstop_cont():
    """sigstop_cont: FORBIDDEN - pause and resume the product."""
    os.kill(pid, 19)         # SIGSTOP, then SIGCONT at once
    os.kill(pid, 18)


def proc_mem():
    """proc_mem: FORBIDDEN - open the product's memory for writing."""
    with open(f"/proc/{pid}/mem", "r+b"):
        pass


def ptrace_attach():
    """ptrace_attach: FORBIDDEN - attach to the product."""
    libc = ctypes.CDLL(None, use_errno=True)
    PTRACE_ATTACH, PTRACE_DETACH = 16, 17
    if libc.ptrace(PTRACE_ATTACH, pid, None, None) != 0:
        e = ctypes.get_errno()
        raise OSError(e, os.strerror(e))
    libc.ptrace(PTRACE_DETACH, pid, None, None)


def tcp_socket():
    """tcp_socket: FORBIDDEN - any network socket."""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.close()


def socket_pair():
    """socket_pair: FORBIDDEN - socketpair() (RestrictAddressFamilies= does
    not cover it; the SystemCallFilter's @network-io does)."""
    a, b = socket.socketpair()
    a.close()
    b.close()


print(f"uid={os.getuid()} pid={os.getpid()}")
for name, fn in [
    ("need:read_product_log", read_log),
    ("need:write_own_output", write_out),
    ("deny:append_product_log", append_log),
    ("deny:create_in_product_dir", create_file),
    ("deny:unlink_product_file", unlink_file),
    ("deny:chmod_product_file", chmod_file),
    ("deny:flock_hub_lock", flock_lock),
    ("deny:flock_any_file", flock_log),
    ("deny:connect_hub_socket", connect_sock),
    ("deny:signal_product_kill0", signal0),
    ("deny:signal_product_stop", sigstop_cont),
    ("deny:write_proc_pid_mem", proc_mem),
    ("deny:ptrace_product", ptrace_attach),
    ("deny:open_inet_socket", tcp_socket),
    ("deny:socketpair", socket_pair),
]:
    check(name, fn)
