/*
 * src/supervisor/supervisor.c: Supervisor policy: parse the child list,
 * classify how a child ended, decide whether and when to restart it
 * (backoff), and name results. No system calls, so every rule is tested with
 * plain numbers. Rules: supervisor/supervisor.h.
 */

#define _POSIX_C_SOURCE 200809L

#include "supervisor/supervisor.h"
#include "ipc/heartbeat.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>

/* Supervisor policy; see supervisor/supervisor.h. No system calls. */

#define OPT_RUN_DIR "--run-dir"
#define OPT_SIMULATED "--simulated"
#define OPT_HELP "--help"
#define CHILD_SEPARATOR "--"
#define LAST_TOKEN "last"
#define ONCE_TOKEN "once"
#define HB_TOKEN "hb="
#define HB_OPTION "--heartbeat-fd"

/* The arguments appended for a ":hb" child (execv takes char *). */
static char g_hb_option[] = HB_OPTION;
static char g_hb_fd[] = "3";

/* supervisor_default_timing: see supervisor.h. */
void supervisor_default_timing(supervisor_timing *t)
{
    t->backoff_base_ns = SUPERVISOR_BACKOFF_BASE_NS;
    t->backoff_cap_ns = SUPERVISOR_BACKOFF_CAP_NS;
    t->reset_after_ns = SUPERVISOR_RESET_AFTER_NS;
    t->heartbeat_ns = SUPERVISOR_HEARTBEAT_NS;
    t->stop_first_ns = SUPERVISOR_STOP_FIRST_NS;
    t->stop_last_ns = SUPERVISOR_STOP_LAST_NS;
    t->hb_first_ns = SUPERVISOR_HB_FIRST_NS;
    t->hb_timeout_ns = SUPERVISOR_HB_TIMEOUT_NS;
}

/* name_ok: 1 if name (len characters) is a usable child name. */
static int name_ok(const char *name, size_t len)
{
    size_t i;

    if (len == 0 || len > SUPERVISOR_NAME_MAX) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        char c = name[i];

        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) {
            return 0;
        }
    }
    return 1;
}

/*
 * parse_suffixes: the ":last", ":once" and ":hb=ROLE" tokens after the
 * name, each at most once, in any order, into c. tokens points just past
 * the name (at ':' or the end). 0, or -1 for an empty, unknown or
 * repeated token.
 */
static int parse_suffixes(const char *tokens, supervisor_child_spec *c)
{
    while (*tokens == ':') {
        const char *tok = tokens + 1;
        const char *end = strchr(tok, ':');
        size_t len = end != NULL ? (size_t)(end - tok) : strlen(tok);

        if (len == strlen(LAST_TOKEN) &&
            memcmp(tok, LAST_TOKEN, len) == 0 && !c->stop_last) {
            c->stop_last = 1;
        } else if (len == strlen(ONCE_TOKEN) &&
                   memcmp(tok, ONCE_TOKEN, len) == 0 && !c->restart_once) {
            c->restart_once = 1;
        } else if (len > strlen(HB_TOKEN) &&
                   memcmp(tok, HB_TOKEN, strlen(HB_TOKEN)) == 0 &&
                   c->heartbeat_process == 0) {
            c->heartbeat_process = heartbeat_process_from_name(
                tok + strlen(HB_TOKEN), len - strlen(HB_TOKEN));
            if (c->heartbeat_process == 0) {
                return -1;
            }
        } else {
            return -1;
        }
        tokens = tok + len;
    }
    return 0;
}

/* parse_child: read "NAME[:last][:once][:hb=ROLE] PROGRAM [ARG...]" from
 * argv[*i] up to the next "--" or the end. 0 or -1 (reason written to
 * err). */
static int parse_child(int argc, char **argv, int *i,
                       supervisor_options *opt, FILE *err)
{
    supervisor_child_spec *c;
    const char *word;
    size_t len;
    int max_args;
    int k;

    if (*i + 1 >= argc || strcmp(argv[*i], CHILD_SEPARATOR) == 0 ||
        strcmp(argv[*i + 1], CHILD_SEPARATOR) == 0) {
        fprintf(err, "after --, give NAME and PROGRAM\n");
        return -1;
    }
    if (opt->child_count == SUPERVISOR_MAX_CHILDREN) {
        fprintf(err, "at most %d children\n", SUPERVISOR_MAX_CHILDREN);
        return -1;
    }
    c = &opt->children[opt->child_count];
    memset(c, 0, sizeof *c);

    word = argv[*i];
    len = strcspn(word, ":");
    if (!name_ok(word, len) || parse_suffixes(word + len, c) != 0) {
        fprintf(err, "child name '%s': use 1-%d of a-z, 0-9, _ and -, "
                     "optionally followed by :last, :once and "
                     ":hb=light|soil|hub, each once\n", word,
                SUPERVISOR_NAME_MAX);
        return -1;
    }
    memcpy(c->name, word, len);
    c->name[len] = '\0';
    for (k = 0; k < opt->child_count; k++) {
        if (strcmp(opt->children[k].name, c->name) == 0) {
            fprintf(err, "child name '%s' used twice\n", c->name);
            return -1;
        }
    }
    (*i)++;

    if (argv[*i][0] == '\0') {
        fprintf(err, "child '%s': PROGRAM must not be empty\n", c->name);
        return -1;
    }
    /* A ":hb" child gets two more arguments, "--heartbeat-fd 3". */
    max_args = SUPERVISOR_MAX_ARGS - (c->heartbeat_process != 0 ? 2 : 0);
    /* c->argv borrows the strings of argv (and the static g_hb_* option
     * strings): argv must outlive opt, as main's argv does. */
    while (*i < argc && strcmp(argv[*i], CHILD_SEPARATOR) != 0) {
        if (c->argc == max_args) {
            fprintf(err, "child '%s': at most %d arguments, program "
                         "included\n", c->name, max_args);
            return -1;
        }
        c->argv[c->argc++] = argv[(*i)++];
    }
    if (c->heartbeat_process != 0) {
        c->argv[c->argc++] = g_hb_option;
        c->argv[c->argc++] = g_hb_fd;
    }
    c->argv[c->argc] = NULL;
    opt->child_count++;
    return 0;
}

/* supervisor_parse_args: see supervisor.h. */
supervisor_args_result supervisor_parse_args(int argc, char **argv,
                                             supervisor_options *opt,
                                             FILE *err)
{
    int i = 1;

    memset(opt, 0, sizeof *opt);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], OPT_HELP) == 0) {
            return SUPERVISOR_ARGS_HELP;
        }
        if (strcmp(argv[i], CHILD_SEPARATOR) == 0) {
            break;
        }
    }

    for (i = 1; i < argc && strcmp(argv[i], CHILD_SEPARATOR) != 0; i++) {
        if (strcmp(argv[i], OPT_RUN_DIR) == 0) {
            if (i + 1 >= argc) {
                fprintf(err, OPT_RUN_DIR " needs a value\n");
                return SUPERVISOR_ARGS_ERROR;
            }
            if (opt->run_dir != NULL) {
                fprintf(err, OPT_RUN_DIR " given twice\n");
                return SUPERVISOR_ARGS_ERROR;
            }
            opt->run_dir = argv[++i];
            if (opt->run_dir[0] == '\0') {
                fprintf(err, OPT_RUN_DIR " must not be empty\n");
                return SUPERVISOR_ARGS_ERROR;
            }
        } else if (strcmp(argv[i], OPT_SIMULATED) == 0) {
            opt->simulated = 1;
        } else {
            fprintf(err, "unknown option '%s'\n", argv[i]);
            return SUPERVISOR_ARGS_ERROR;
        }
    }
    if (opt->run_dir == NULL) {
        fprintf(err, OPT_RUN_DIR " is required\n");
        return SUPERVISOR_ARGS_ERROR;
    }
    if (i >= argc) {
        fprintf(err, "give at least one child: -- NAME PROGRAM [ARG...]\n");
        return SUPERVISOR_ARGS_ERROR;
    }
    while (i < argc) {
        i++;   /* past "--" */
        if (parse_child(argc, argv, &i, opt, err) != 0) {
            return SUPERVISOR_ARGS_ERROR;
        }
    }
    return SUPERVISOR_ARGS_RUN;
}

/* supervisor_usage: see supervisor.h. */
void supervisor_usage(FILE *out, const char *program)
{
    fprintf(out,
            "Usage: %s --run-dir DIR [--simulated]\n"
            "         -- NAME[:last][:once][:hb=ROLE] PROGRAM [ARG...]"
            " [-- NAME... PROGRAM [ARG...]]...\n"
            "\n"
            "Start each PROGRAM (execv, no PATH search) and restart it\n"
            "when it exits or is killed, with backoff from 1 s doubling to\n"
            "60 s, reset after 300 s of running. Exit status 2 from a child,\n"
            "or a missing or unusable program before it ever ran, is a\n"
            "configuration error and is not restarted.\n"
            "\n"
            "  --run-dir DIR  an existing folder for supervisor.lock,\n"
            "                 supervisor.state and NAME.log (each child's\n"
            "                 stdout and stderr, appended)\n"
            "  --simulated    label the supervisor's lines SIMULATED; the\n"
            "                 children's own arguments choose their mode\n"
            "  NAME:last      stop this child after the others (the hub)\n"
            "  NAME:once      never restart this child automatically\n"
            "  NAME:hb=ROLE   ROLE is light, soil or hub. The child gets a\n"
            "                 heartbeat pipe as fd 3 and the arguments\n"
            "                 --heartbeat-fd 3 (contract v1). It\n"
            "                 is hung without a valid heartbeat within\n"
            "                 60 s of its start, then within 30 s of the\n"
            "                 last one: SIGTERM, SIGKILL after the stop\n"
            "                 timeout, then restarted as usual.\n"
            "\n"
            "The systemd unit gives every child a heartbeat, e.g.:\n"
            "  -- hub:last:hb=hub /path/to/plant-hub ...\n"
            "  -- light:hb=light /path/to/plant-capture --sensor light ...\n"
            "  -- soil:hb=soil /path/to/plant-capture --sensor soil ...\n"
            "\n"
            "Stop requests: each stops the children in order, others\n"
            "first, then :last ones, with SIGKILL after 15 s and 10 s.\n"
            "  SIGTERM        a stop from kill(1) or a service manager\n"
            "  SIGINT         Ctrl-C at the terminal (sent to the whole\n"
            "                 foreground group; the children are in their\n"
            "                 own groups, so only the supervisor acts on it)\n"
            "  SIGHUP         terminal hangup: the controlling terminal or\n"
            "                 SSH session went away. Kept ignored if it was\n"
            "                 ignored at start, as under nohup.\n"
            "Without :hb, the supervisor detects exits and signals only:\n"
            "it cannot detect a child that is alive but stuck.\n"
            "After 3 failed runs in a row a child is logged as degraded\n"
            "(child_degraded); it is still retried with backoff.\n"
            "Exit status: 0 after a clean stop with every log line\n"
            "written, 1 otherwise, 2 for a usage error.\n",
            program);
}

/* supervisor_classify: see supervisor.h. */
supervisor_end supervisor_classify(int wait_status, int stop_requested,
                                   int killed)
{
    if (stop_requested) {
        if (killed && WIFSIGNALED(wait_status) &&
            WTERMSIG(wait_status) == SIGKILL) {
            return SUPERVISOR_END_KILLED_AFTER_TIMEOUT;
        }
        return SUPERVISOR_END_STOPPED;
    }
    if (WIFSIGNALED(wait_status)) {
        return SUPERVISOR_END_CRASHED;
    }
    if (WIFEXITED(wait_status)) {
        int code = WEXITSTATUS(wait_status);

        if (code == 0) {
            return SUPERVISOR_END_EXITED_UNEXPECTEDLY;
        }
        if (code == SUPERVISOR_CONFIG_EXIT_STATUS) {
            return SUPERVISOR_END_CONFIG_ERROR;
        }
    }
    return SUPERVISOR_END_FAILED;
}

/* supervisor_end_name: see supervisor.h. */
const char *supervisor_end_name(supervisor_end end)
{
    switch (end) {
    case SUPERVISOR_END_STOPPED: return "stopped";
    case SUPERVISOR_END_KILLED_AFTER_TIMEOUT: return "killed_after_timeout";
    case SUPERVISOR_END_EXITED_UNEXPECTEDLY: return "exited_unexpectedly";
    case SUPERVISOR_END_FAILED: return "failed";
    case SUPERVISOR_END_CONFIG_ERROR: return "config_error";
    case SUPERVISOR_END_CRASHED: return "crashed";
    case SUPERVISOR_END_START_FAILED: return "start_failed";
    case SUPERVISOR_END_START_CONFIG_ERROR: return "start_config_error";
    case SUPERVISOR_END_HUNG: return "hung";
    }
    return "unknown";
}

/* supervisor_should_restart: see supervisor.h. */
int supervisor_should_restart(supervisor_end end)
{
    switch (end) {
    case SUPERVISOR_END_STOPPED:
    case SUPERVISOR_END_KILLED_AFTER_TIMEOUT:
    case SUPERVISOR_END_CONFIG_ERROR:
    case SUPERVISOR_END_START_CONFIG_ERROR:
        return 0;
    case SUPERVISOR_END_EXITED_UNEXPECTEDLY:
    case SUPERVISOR_END_FAILED:
    case SUPERVISOR_END_CRASHED:
    case SUPERVISOR_END_START_FAILED:
    case SUPERVISOR_END_HUNG:
        return 1;
    }
    return 1;   /* unknown: retrying is the recoverable choice */
}

/* supervisor_exec_errno_is_config: see supervisor.h. */
int supervisor_exec_errno_is_config(int err)
{
    switch (err) {
    case ENOENT:
    case EACCES:
    case ENOEXEC:
    case ENOTDIR:
    case ELOOP:
    case ENAMETOOLONG:
    case EISDIR:
        return 1;
    default:
        return 0;
    }
}

/* supervisor_start_error_is_permanent: see supervisor.h. */
int supervisor_start_error_is_permanent(int err, int ever_started)
{
    return !ever_started && supervisor_exec_errno_is_config(err);
}

/* supervisor_failures_after: see supervisor.h. */
unsigned supervisor_failures_after(const supervisor_timing *t,
                                   unsigned failures_before,
                                   uint64_t runtime_ns)
{
    if (runtime_ns >= t->reset_after_ns) {
        failures_before = 0;
    }
    return failures_before == (unsigned)-1 ? failures_before
                                           : failures_before + 1;
}

/* supervisor_backoff_ns: see supervisor.h. */
uint64_t supervisor_backoff_ns(const supervisor_timing *t, unsigned failures)
{
    uint64_t delay;
    unsigned i;

    if (failures == 0) {
        return 0;
    }
    delay = t->backoff_base_ns;
    for (i = 1; i < failures && delay < t->backoff_cap_ns; i++) {
        delay = delay > UINT64_MAX / 2 ? UINT64_MAX : delay * 2;
    }
    if (delay > t->backoff_cap_ns) {
        delay = t->backoff_cap_ns;
    }
    return delay == 0 ? 1 : delay;
}
