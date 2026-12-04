#ifndef SUPERVISOR_SUPERVISOR_LINUX_H
#define SUPERVISOR_SUPERVISOR_LINUX_H

#include "supervisor/supervisor.h"

#include <stdio.h>

/*
 * The plant-supervisor process around the policy in supervisor.h.
 *
 * DETECTS: a child that exits or is killed by a signal (waitpid after
 * SIGCHLD), and a ":hb" child that is alive but sends no valid heartbeat
 * in time (see "Heartbeats" below). DOES NOT DETECT: a stuck child
 * started without ":hb". The heartbeat contract (ipc/heartbeat.h) was
 * agreed by Michael on PR #32, 2026-12-03. plant-capture sends
 * heartbeats (--heartbeat-fd); plant-hub does not yet, so the hub must not be given ":hb" until it
 * does (it would be found hung 60 s after every start).
 *
 * Startup, in this order:
 * 1. Ignore SIGPIPE; catch SIGCHLD and three stop requests: SIGTERM
 *    (kill(1) or a service manager), SIGINT (Ctrl-C at the terminal) and
 *    SIGHUP (terminal hangup: the controlling terminal or SSH session
 *    went away; it stays ignored if it was ignored at start, as under
 *    nohup). Block all four; they are only unblocked inside pselect, so
 *    none is missed just before the wait.
 * 2. Log supervisor_start (PID, boot ID, what is and is not detected).
 * 3. Take a non-blocking flock on RUN_DIR/supervisor.lock (close-on-exec,
 *    never deleted). If another supervisor holds it: log lock_busy, exit
 *    1, and touch nothing else. The lock is what makes the state marker
 *    safe: only the lock holder reads or writes it.
 * 4. Read RUN_DIR/supervisor.state and log previous_run (see below).
 * 5. Write state=running there (temporary file, fsync, rename, fsync of
 *    the folder).
 * 6. Open /dev/null and RUN_DIR/NAME.log (O_APPEND) for every child.
 * 7. Start every child, then log the first heartbeat.
 *
 * State marker. previous_run is "none" (no marker), "clean_stop" (the last
 * holder wrote state=stopped), "unclean" (it still said state=running) or
 * "unknown" (unreadable or malformed). "unclean" only means the previous
 * supervisor did NOT record a clean stop. It does not prove why: a crash,
 * SIGKILL, a failed exit, a power loss or a reboot all look the same. The
 * previous boot ID is logged, so the reader can see whether a reboot came
 * in between.
 *
 * Children. Each starts with fork and execv, in its OWN process group
 * (setpgid in both the child and the parent), so a terminal Ctrl-C or a
 * signal to the supervisor's group reaches only the supervisor, which
 * then stops the children in the order below. A systemd unit for the
 * supervisor must likewise use KillMode=mixed, not the default
 * control-group, or systemd signals every child at once. A stop signal
 * is noted before exits are reaped, so a child that ended on the same
 * signal counts as stopped and is never restarted. Before execv the
 * child sets
 * a parent-death signal (Linux PR_SET_PDEATHSIG, SIGTERM), then checks
 * getppid(): if the supervisor already died in that window, the child
 * exits with SUPERVISOR_ORPHAN_EXIT_STATUS instead of running unsupervised.
 * It restores the signal mask, resets SIGPIPE to the default, and gets
 * /dev/null on stdin and NAME.log on stdout and stderr. Every
 * descriptor the supervisor opens is close-on-exec, and the child also
 * closes every other descriptor from 3 up (below the open-file limit,
 * at most 65536) before execv, so nothing the supervisor itself
 * inherited reaches the program. A failure before execv
 * (and execv's own errno) reaches the supervisor through a close-on-exec
 * pipe, so start_failed carries the stage and errno. On systems without
 * PR_SET_PDEATHSIG (macOS) there is no parent-death signal: children of a
 * killed supervisor keep running, and this is logged at startup.
 *
 * Restarts follow supervisor.h: backoff from the base, doubling to the
 * cap, reset after a run of reset_after_ns. Exit status 2, and a missing
 * or unusable program BEFORE it has ever run, are configuration errors
 * and are not restarted; the same exec errors after it has run once are
 * retried (likely_config=1 in the log). A child marked ":once" is never
 * restarted. Everything else is retried for as long as the supervisor
 * runs. The child's signal handlers are reset to the default before the
 * signal mask is restored, so a stop or parent-death SIGTERM that is
 * already pending ends it before execv. A child gets the supervisor's
 * original signal mask, except that SIGTERM is always unblocked.
 *
 * Heartbeats (":hb=ROLE" children only). Each run gets a new pipe: the
 * write end is fd 3 in the child (O_NONBLOCK, not close-on-exec; every
 * descriptor from 4 up is closed), and "--heartbeat-fd 3" is appended to
 * its arguments. The supervisor keeps the read end (non-blocking,
 * close-on-exec), waits on it in pselect and reads it until empty.
 * - The first valid message is due hb_first_ns after execv succeeded
 *   (logged as due_mono_ns), each later one hb_timeout_ns after the last
 *   valid one was read, by the supervisor's own clock; mono_ns in the
 *   message is never used.
 * - heartbeat_first and child_state (OK/DEGRADED changes) are logged.
 *   DEGRADED never causes a restart.
 * - A malformed message (heartbeat_malformed reason=...) never moves the
 *   deadline; the first 10 per run are logged, the rest counted: each
 *   ":hb" child_exit line ends with that run's hb_valid, hb_malformed and
 *   hb_partial, and the periodic heartbeat line has hb_malformed (all
 *   runs).
 * - Reads are bounded: at most 16 reads (4 KiB) per loop pass for a
 *   running child, so a child writing faster than the supervisor reads
 *   cannot starve the stop, deadline and reap checks. The pipe of a child
 *   that has ended is drained with up to 1024 reads (256 KiB, four times a
 *   default pipe); past that, heartbeat_drain_capped is logged once and
 *   the rest is discarded.
 * - At end-of-file or a read error, an unfinished message is discarded
 *   (heartbeat_partial) and the read end is closed; a child still
 *   running is hung at its deadline (child_hung pipe_open=0).
 * - A hung child: child_hung (with counts, detected_mono_ns and
 *   kill_due_mono_ns), SIGTERM, then SIGKILL stop_first_ns (stop_last_ns
 *   for :last) after detection. It ends as end=hung and
 *   follows the restart rules (":once" is respected). A stop request
 *   during this wins: the run then ends as a stopped one, and the stop
 *   sequence's own SIGTERM and SIGKILL deadline replace the hang's
 *   (so the child may get a second SIGTERM).
 *
 * Degraded children (any child). After SUPERVISOR_DEGRADED_FAILURES
 * failed runs in a row, child_degraded is logged once; it is still
 * retried with backoff. (Once the hub runs without ":once", a hub that
 * refuses a damaged log is retried like this; the supervisor never
 * touches the log file. With ":once" it is not retried at all.) A run
 * that lasts reset_after_ns logs child_recovered, while it runs or at
 * its end. The periodic heartbeat line counts degraded children (not
 * given-up ones) and hangs.
 *
 * Stop (any of the three stop requests): cancel pending restarts, SIGTERM
 * every child not marked :last, SIGKILL any still running after
 * stop_first_ns; then the same for the :last children with stop_last_ns.
 * Once all are reaped, write state=stopped and exit 0 (1 if any log line
 * failed).
 *
 * Text log: every line is "<LIVE|SIMULATED> process=supervisor
 * event=<event> mono_ns=<ns>" and fields; a failed clock read prints
 * mono_ns=none and mono_errno=<n> at the end. A failed log write does
 * NOT stop supervision (stopping would also stop monitoring): the first
 * failure is reported on stderr, every failure is counted, and the
 * supervisor exits 1 at its next stop instead of 0.
 *
 * Fatal errors (clock or pselect failure, or a failed setup step before
 * any child starts): stop the children as above, timed with nanosleep,
 * leave the marker at state=running (so the next start logs "unclean"),
 * and exit 1.
 */

#define SUPERVISOR_LOCK_NAME "supervisor.lock"
#define SUPERVISOR_STATE_NAME "supervisor.state"
#define SUPERVISOR_STATE_TMP_NAME "supervisor.state.tmp"
#define SUPERVISOR_LOG_SUFFIX ".log"
/* A child whose supervisor died before it could set the death signal. */
#define SUPERVISOR_ORPHAN_EXIT_STATUS 125
/* A child that failed before or in execv (the errno went to the pipe). */
#define SUPERVISOR_START_FAILED_EXIT_STATUS 127

/*
 * supervisor_run: run until a stop signal or a fatal error. log must
 * outlive the call. Returns the exit status: 0 after a clean stop with
 * every log line written, 1 otherwise.
 */
int supervisor_run(const supervisor_options *opt,
                   const supervisor_timing *timing, FILE *log);

#endif
