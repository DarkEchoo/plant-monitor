#define _POSIX_C_SOURCE 200809L

#include "supervisor/supervisor.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

/*
 * Tests for the supervisor policy (no system calls in the code under
 * test). Process tests are in test_supervisor_linux.c.
 */

#define S_NS UINT64_C(1000000000)

/* exited/signaled: build a real wait status by running a child. */
static int real_status(int exit_code, int signal_number)
{
    int status = 0;
    pid_t pid = fork();

    assert(pid >= 0);
    if (pid == 0) {
        if (signal_number != 0) {
            struct rlimit no_core = {0, 0};

            /* A deliberate crash: leave no core file or crash report
             * (not dumpable: see the abort mode in fake_child.c). */
            if (setrlimit(RLIMIT_CORE, &no_core) != 0) {
                _exit(99);
            }
#ifdef __linux__
            if (prctl(PR_SET_DUMPABLE, 0UL, 0UL, 0UL, 0UL) != 0) {
                _exit(98);
            }
#endif
            signal(signal_number, SIG_DFL);
            raise(signal_number);
        }
        _exit(exit_code);
    }
    assert(waitpid(pid, &status, 0) == pid);
    return status;
}

/* test_default_timing: the agreed provisional production values. */
static void test_default_timing(void)
{
    supervisor_timing t;

    supervisor_default_timing(&t);
    assert(t.backoff_base_ns == 1 * S_NS);
    assert(t.backoff_cap_ns == 60 * S_NS);
    assert(t.reset_after_ns == 300 * S_NS);
    assert(t.heartbeat_ns == 10 * S_NS);
    assert(t.stop_first_ns == 15 * S_NS);
    assert(t.stop_last_ns == 10 * S_NS);
}

/* test_backoff: 1, 2, 4, 8, 16, 32, then 60 forever, with no overflow. */
static void test_backoff(void)
{
    supervisor_timing t;
    static const uint64_t want[] = {0, 1, 2, 4, 8, 16, 32, 60, 60, 60};
    unsigned i;

    supervisor_default_timing(&t);
    for (i = 0; i < sizeof want / sizeof want[0]; i++) {
        assert(supervisor_backoff_ns(&t, i) == want[i] * S_NS);
    }
    assert(supervisor_backoff_ns(&t, 63) == 60 * S_NS);
    assert(supervisor_backoff_ns(&t, 64) == 60 * S_NS);
    assert(supervisor_backoff_ns(&t, 1000) == 60 * S_NS);
    assert(supervisor_backoff_ns(&t, (unsigned)-1) == 60 * S_NS);

    /* A cap below the base still bounds the delay, and it is never 0. */
    t.backoff_base_ns = 5;
    t.backoff_cap_ns = 3;
    assert(supervisor_backoff_ns(&t, 1) == 3);
    t.backoff_base_ns = 0;
    t.backoff_cap_ns = 0;
    assert(supervisor_backoff_ns(&t, 1) == 1);
}

/* test_reset: only a run of at least reset_after_ns resets the count. */
static void test_reset(void)
{
    supervisor_timing t;

    supervisor_default_timing(&t);
    assert(supervisor_failures_after(&t, 0, 0) == 1);
    assert(supervisor_failures_after(&t, 6, 299 * S_NS) == 7);
    assert(supervisor_failures_after(&t, 6, 300 * S_NS) == 1);
    assert(supervisor_failures_after(&t, 6, 3000 * S_NS) == 1);
    assert(supervisor_failures_after(&t, (unsigned)-1, 0) == (unsigned)-1);
    assert(supervisor_backoff_ns(&t, supervisor_failures_after(&t, 9,
                                                   300 * S_NS)) == 1 * S_NS);
}

/* test_classify: every row of the policy table, on real wait statuses. */
static void test_classify(void)
{
    int ok = real_status(0, 0);
    int fail = real_status(1, 0);
    int fail3 = real_status(3, 0);
    int config = real_status(2, 0);
    int abrt = real_status(0, SIGABRT);
    int segv = real_status(0, SIGSEGV);
    int term = real_status(0, SIGTERM);
    int kill9 = real_status(0, SIGKILL);

    assert(supervisor_classify(ok, 0, 0) ==
           SUPERVISOR_END_EXITED_UNEXPECTEDLY);
    assert(supervisor_classify(fail, 0, 0) == SUPERVISOR_END_FAILED);
    assert(supervisor_classify(fail3, 0, 0) == SUPERVISOR_END_FAILED);
    assert(supervisor_classify(config, 0, 0) == SUPERVISOR_END_CONFIG_ERROR);
    assert(supervisor_classify(abrt, 0, 0) == SUPERVISOR_END_CRASHED);
    assert(supervisor_classify(segv, 0, 0) == SUPERVISOR_END_CRASHED);
    assert(supervisor_classify(term, 0, 0) == SUPERVISOR_END_CRASHED);
    assert(supervisor_classify(kill9, 0, 0) == SUPERVISOR_END_CRASHED);

    /* After a stop request nothing is restarted, whatever the status. */
    assert(supervisor_classify(ok, 1, 0) == SUPERVISOR_END_STOPPED);
    assert(supervisor_classify(term, 1, 0) == SUPERVISOR_END_STOPPED);
    assert(supervisor_classify(fail, 1, 0) == SUPERVISOR_END_STOPPED);
    assert(supervisor_classify(config, 1, 0) == SUPERVISOR_END_STOPPED);
    assert(supervisor_classify(kill9, 1, 1) ==
           SUPERVISOR_END_KILLED_AFTER_TIMEOUT);
    /* A child that exits by itself after the SIGKILL was sent. */
    assert(supervisor_classify(ok, 1, 1) == SUPERVISOR_END_STOPPED);
}

/* test_restart_rule: only stops and configuration errors end retries. */
static void test_restart_rule(void)
{
    assert(!supervisor_should_restart(SUPERVISOR_END_STOPPED));
    assert(!supervisor_should_restart(SUPERVISOR_END_KILLED_AFTER_TIMEOUT));
    assert(!supervisor_should_restart(SUPERVISOR_END_CONFIG_ERROR));
    assert(!supervisor_should_restart(SUPERVISOR_END_START_CONFIG_ERROR));
    assert(supervisor_should_restart(SUPERVISOR_END_EXITED_UNEXPECTEDLY));
    assert(supervisor_should_restart(SUPERVISOR_END_FAILED));
    assert(supervisor_should_restart(SUPERVISOR_END_CRASHED));
    assert(supervisor_should_restart(SUPERVISOR_END_START_FAILED));
    assert(strcmp(supervisor_end_name(SUPERVISOR_END_CRASHED),
                  "crashed") == 0);
    assert(strcmp(supervisor_end_name(SUPERVISOR_END_CONFIG_ERROR),
                  "config_error") == 0);
    assert(strcmp(supervisor_end_name((supervisor_end)99), "unknown") == 0);
}

/* test_exec_errno: a missing or unusable program is permanent; resource
 * shortages and a binary being rebuilt are retried. */
static void test_exec_errno(void)
{
    assert(supervisor_exec_errno_is_config(ENOENT));
    assert(supervisor_exec_errno_is_config(EACCES));
    assert(supervisor_exec_errno_is_config(ENOEXEC));
    assert(supervisor_exec_errno_is_config(ENOTDIR));
    assert(supervisor_exec_errno_is_config(ELOOP));
    assert(supervisor_exec_errno_is_config(ENAMETOOLONG));
    assert(supervisor_exec_errno_is_config(EISDIR));
    assert(!supervisor_exec_errno_is_config(ENOMEM));
    assert(!supervisor_exec_errno_is_config(EAGAIN));
    assert(!supervisor_exec_errno_is_config(EMFILE));
    assert(!supervisor_exec_errno_is_config(ENFILE));
    assert(!supervisor_exec_errno_is_config(ETXTBSY));
    assert(!supervisor_exec_errno_is_config(EIO));
    assert(!supervisor_exec_errno_is_config(0));

    /* Permanent only before the program has ever run. */
    assert(supervisor_start_error_is_permanent(ENOENT, 0));
    assert(supervisor_start_error_is_permanent(EACCES, 0));
    assert(!supervisor_start_error_is_permanent(ENOENT, 1));
    assert(!supervisor_start_error_is_permanent(EACCES, 1));
    assert(!supervisor_start_error_is_permanent(ENOEXEC, 1));
    assert(!supervisor_start_error_is_permanent(ETXTBSY, 0));
}

/* parse: run supervisor_parse_args on a NULL-terminated list. */
static supervisor_args_result parse(char **args, supervisor_options *opt,
                                    char *err_text, size_t err_size)
{
    int argc = 0;
    FILE *err = tmpfile();
    supervisor_args_result r;
    size_t n;

    assert(err != NULL);
    while (args[argc] != NULL) {
        argc++;
    }
    r = supervisor_parse_args(argc, args, opt, err);
    rewind(err);
    n = fread(err_text, 1, err_size - 1, err);
    err_text[n] = '\0';
    assert(fclose(err) == 0);
    return r;
}

/* test_parse_ok: three children, the hub stopped last, argv kept. */
static void test_parse_ok(void)
{
    char *args[] = {"plant-supervisor", "--run-dir", "/run/x", "--simulated",
                    "--", "light", "./plant-capture", "--sensor", "light",
                    "--", "soil", "./plant-capture", "--sensor", "soil",
                    "--", "hub:once:last", "./plant-hub", NULL};
    supervisor_options opt;
    char err[256];

    assert(parse(args, &opt, err, sizeof err) == SUPERVISOR_ARGS_RUN);
    assert(err[0] == '\0');
    assert(strcmp(opt.run_dir, "/run/x") == 0);
    assert(opt.simulated == 1);
    assert(opt.child_count == 3);
    assert(strcmp(opt.children[0].name, "light") == 0);
    assert(opt.children[0].stop_last == 0);
    assert(opt.children[0].restart_once == 0);
    assert(opt.children[0].argc == 3);
    assert(opt.children[0].argv[0] == args[6]);
    assert(opt.children[0].argv[2] == args[8]);
    assert(opt.children[0].argv[3] == NULL);
    assert(strcmp(opt.children[2].name, "hub") == 0);
    assert(opt.children[2].stop_last == 1);
    assert(opt.children[2].restart_once == 1);
    assert(opt.children[2].argc == 1);
    assert(opt.children[2].argv[1] == NULL);
}

/* expect_error: parsing fails and names the problem. */
static void expect_error(char **args, const char *needle)
{
    supervisor_options opt;
    char err[512];

    assert(parse(args, &opt, err, sizeof err) == SUPERVISOR_ARGS_ERROR);
    if (strstr(err, needle) == NULL) {
        fprintf(stderr, "missing \"%s\" in: %s\n", needle, err);
        assert(0);
    }
}

/* test_parse_errors: every refused command line. */
static void test_parse_errors(void)
{
    char *no_dir[] = {"s", "--", "a", "./p", NULL};
    char *empty_dir[] = {"s", "--run-dir", "", "--", "a", "./p", NULL};
    char *no_child[] = {"s", "--run-dir", "d", NULL};
    char *no_child2[] = {"s", "--run-dir", "d", "--", NULL};
    char *no_prog[] = {"s", "--run-dir", "d", "--", "a", NULL};
    char *no_prog2[] = {"s", "--run-dir", "d", "--", "a", "--", "b", "./p",
                        NULL};
    char *bad_name[] = {"s", "--run-dir", "d", "--", "A", "./p", NULL};
    char *bad_name2[] = {"s", "--run-dir", "d", "--", "../x", "./p", NULL};
    char *long_name[] = {"s", "--run-dir", "d", "--",
                         "abcdefghijklmnopq", "./p", NULL};
    char *empty_name[] = {"s", "--run-dir", "d", "--", ":last", "./p",
                          NULL};
    char *bad_suffix[] = {"s", "--run-dir", "d", "--", "a:first", "./p",
                          NULL};
    char *twice_once[] = {"s", "--run-dir", "d", "--", "a:once:once", "./p",
                          NULL};
    char *only_once[] = {"s", "--run-dir", "d", "--", ":once", "./p", NULL};
    char *dup[] = {"s", "--run-dir", "d", "--", "a", "./p", "--", "a:last",
                   "./q", NULL};
    char *unknown[] = {"s", "--run-dir", "d", "--verbose", "--", "a", "./p",
                       NULL};
    char *twice[] = {"s", "--run-dir", "d", "--run-dir", "e", "--", "a",
                     "./p", NULL};
    char *missing_value[] = {"s", "--run-dir", NULL};
    char *empty_prog[] = {"s", "--run-dir", "d", "--", "a", "", NULL};
    /* 3 options, (limit + 1) children of 3 words each, and the NULL. */
    char *many[3 + (SUPERVISOR_MAX_CHILDREN + 1) * 3 + 1];
    /* 5 words, (limit + 1) arguments, and the NULL. */
    char *many_args[5 + SUPERVISOR_MAX_ARGS + 1 + 1];
    char names[SUPERVISOR_MAX_CHILDREN + 1][4];
    int i;
    int n = 0;

    expect_error(no_dir, "--run-dir is required");
    expect_error(empty_dir, "--run-dir must not be empty");
    expect_error(no_child, "at least one child");
    expect_error(no_child2, "after --, give NAME and PROGRAM");
    expect_error(no_prog, "after --, give NAME and PROGRAM");
    expect_error(no_prog2, "after --, give NAME and PROGRAM");
    expect_error(bad_name, "child name");
    expect_error(bad_name2, "child name");
    expect_error(long_name, "child name");
    expect_error(empty_name, "child name");
    expect_error(bad_suffix, "child name");
    expect_error(twice_once, "child name");
    expect_error(only_once, "child name");
    expect_error(dup, "used twice");
    expect_error(unknown, "unknown option");
    expect_error(twice, "given twice");
    expect_error(missing_value, "--run-dir needs a value");
    expect_error(empty_prog, "PROGRAM must not be empty");

    /* One child more than the limit. */
    many[n++] = "s";
    many[n++] = "--run-dir";
    many[n++] = "d";
    for (i = 0; i <= SUPERVISOR_MAX_CHILDREN; i++) {
        (void)snprintf(names[i], sizeof names[i], "c%d", i);
        many[n++] = "--";
        many[n++] = names[i];
        many[n++] = "./p";
    }
    many[n] = NULL;
    expect_error(many, "at most 8 children");

    /* One argument more than the limit. */
    n = 0;
    many_args[n++] = "s";
    many_args[n++] = "--run-dir";
    many_args[n++] = "d";
    many_args[n++] = "--";
    many_args[n++] = "a";
    for (i = 0; i <= SUPERVISOR_MAX_ARGS; i++) {
        many_args[n++] = "./p";
    }
    many_args[n] = NULL;
    expect_error(many_args, "at most 32 arguments");
}

/* test_parse_heartbeat: ":hb=ROLE" in any order with the other
 * suffixes; it appends "--heartbeat-fd 3" and lowers the argument limit
 * by two. */
static void test_parse_heartbeat(void)
{
    char *args[] = {"s", "--run-dir", "d",
                    "--", "light:hb=light", "./cap", "--sensor", "light",
                    "--", "soil:hb=soil:once", "./cap",
                    "--", "hub:last:hb=hub:once", "./hub", "--data-dir", "x",
                    "--", "plain", "./p", NULL};
    char *bad_role[] = {"s", "--run-dir", "d", "--", "a:hb=lamp", "./p",
                        NULL};
    char *empty_role[] = {"s", "--run-dir", "d", "--", "a:hb=", "./p",
                          NULL};
    char *no_eq[] = {"s", "--run-dir", "d", "--", "a:hb", "./p", NULL};
    char *twice_hb[] = {"s", "--run-dir", "d", "--", "a:hb=hub:hb=hub",
                        "./p", NULL};
    char *trailing[] = {"s", "--run-dir", "d", "--", "a:last:", "./p",
                        NULL};
    char *hb_name[] = {"s", "--run-dir", "d", "--", ":hb=hub", "./p", NULL};
    /* 5 words, (limit - 1) arguments, and the NULL: one over the ":hb"
     * limit, which is two below the plain one. */
    char *many_args[5 + SUPERVISOR_MAX_ARGS - 1 + 1];
    supervisor_options opt;
    char err[512];
    int i;
    int n = 0;

    assert(parse(args, &opt, err, sizeof err) == SUPERVISOR_ARGS_RUN);
    assert(opt.child_count == 4);
    assert(opt.children[0].heartbeat_process == 1);
    assert(opt.children[0].argc == 5);
    assert(opt.children[0].argv[2] == args[7]);
    assert(strcmp(opt.children[0].argv[3], "--heartbeat-fd") == 0);
    assert(strcmp(opt.children[0].argv[4], "3") == 0);
    assert(opt.children[0].argv[5] == NULL);
    assert(opt.children[1].heartbeat_process == 2);
    assert(opt.children[1].restart_once == 1);
    assert(opt.children[1].argc == 3);
    assert(strcmp(opt.children[2].name, "hub") == 0);
    assert(opt.children[2].heartbeat_process == 3);
    assert(opt.children[2].stop_last == 1 && opt.children[2].restart_once);
    assert(opt.children[2].argc == 5);
    assert(strcmp(opt.children[2].argv[3], "--heartbeat-fd") == 0);
    assert(opt.children[3].heartbeat_process == 0);
    assert(opt.children[3].argc == 1 && opt.children[3].argv[1] == NULL);

    expect_error(bad_role, "child name");
    expect_error(empty_role, "child name");
    expect_error(no_eq, "child name");
    expect_error(twice_hb, "child name");
    expect_error(trailing, "child name");
    expect_error(hb_name, "child name");
    expect_error(bad_role, ":hb=light|soil|hub");

    many_args[n++] = "s";
    many_args[n++] = "--run-dir";
    many_args[n++] = "d";
    many_args[n++] = "--";
    many_args[n++] = "a:hb=hub";
    for (i = 0; i < SUPERVISOR_MAX_ARGS - 1; i++) {
        many_args[n++] = "./p";
    }
    many_args[n] = NULL;
    expect_error(many_args, "at most 30 arguments");
    many_args[n - 1] = NULL;   /* exactly the limit is accepted */
    assert(parse(many_args, &opt, err, sizeof err) == SUPERVISOR_ARGS_RUN);
    assert(opt.children[0].argc == SUPERVISOR_MAX_ARGS);
    assert(opt.children[0].argv[SUPERVISOR_MAX_ARGS] == NULL);
}

/* test_hung_policy: a hung run is restartable, named, and the deadlines
 * default to the agreed contract's 60 s and 30 s. */
static void test_hung_policy(void)
{
    supervisor_timing t;

    assert(supervisor_should_restart(SUPERVISOR_END_HUNG) == 1);
    assert(strcmp(supervisor_end_name(SUPERVISOR_END_HUNG), "hung") == 0);
    supervisor_default_timing(&t);
    assert(t.hb_first_ns == UINT64_C(60000000000));
    assert(t.hb_timeout_ns == UINT64_C(30000000000));
}

/* test_parse_help: --help wins and writes nothing to err. */
static void test_parse_help(void)
{
    char *args[] = {"s", "--help", NULL};
    supervisor_options opt;
    char err[64];
    FILE *out = tmpfile();
    char text[4096];
    size_t n;

    assert(parse(args, &opt, err, sizeof err) == SUPERVISOR_ARGS_HELP);
    assert(err[0] == '\0');
    assert(out != NULL);
    supervisor_usage(out, "plant-supervisor");
    rewind(out);
    n = fread(text, 1, sizeof text - 1, out);
    assert(n < sizeof text - 1);   /* the whole text fit */
    text[n] = '\0';
    assert(fclose(out) == 0);
    assert(strstr(text, "Usage: plant-supervisor --run-dir DIR") != NULL);
    assert(strstr(text, "cannot detect a child that is alive but stuck")
           != NULL);
    assert(strstr(text, "NAME:once") != NULL);
    assert(strstr(text, "SIGINT         Ctrl-C at the terminal") != NULL);
    assert(strstr(text, "SIGHUP         terminal hangup") != NULL);
    assert(strstr(text, "NAME:once      never restart this child "
                        "automatically\n") != NULL);
    assert(strstr(text, "storage recovery") == NULL);   /* it exists now */
    /* The deployed unit (deploy/systemd): every child has a heartbeat,
     * and the hub is restarted (no ":once"). */
    assert(strstr(text, "hub:last:once") == NULL);
    assert(strstr(text, "-- hub:last:hb=hub /path/to/plant-hub") != NULL);
    assert(strstr(text, "-- light:hb=light /path/to/plant-capture "
                        "--sensor light") != NULL);
    assert(strstr(text, "-- soil:hb=soil /path/to/plant-capture "
                        "--sensor soil") != NULL);
    assert(strstr(text, "NAME:hb=ROLE   ROLE is light, soil or hub") != NULL);
    assert(strstr(text, "--heartbeat-fd 3 (contract v1)") != NULL);
    assert(strstr(text, "60 s of its start, then within 30 s") != NULL);
    assert(strstr(text, "(child_degraded)") != NULL);
}

/* main: run every policy test. */
int main(void)
{
    test_default_timing();
    test_backoff();
    test_reset();
    test_classify();
    test_restart_rule();
    test_exec_errno();
    test_parse_ok();
    test_parse_errors();
    test_parse_heartbeat();
    test_hung_policy();
    test_parse_help();
    puts("supervisor policy tests passed");
    return 0;
}
