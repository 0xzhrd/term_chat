/* main.c : argument parsing, signal setup and mode dispatch. */
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "secure.h"
#include "session.h"
#include "ui.h"

volatile sig_atomic_t g_running = 1;
volatile sig_atomic_t g_terminal_resized = 0;

static void on_signal(int signum)
{
    if(signum == SIGWINCH)
    {
        g_terminal_resized = 1;
        return;
    }
    /* SIGINT / SIGTERM / SIGHUP / SIGQUIT: stop the loops and put the tty back now,
     * in case we are stuck in a blocking call. tcsetattr is signal-safe. */
    g_running = 0;
    term_restore_state();
}

static void setup_signal_handlers(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;               /* no SA_RESTART: we want select() to wake up */

    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGHUP, &sa, NULL);
    (void)sigaction(SIGQUIT, &sa, NULL);   /* Ctrl+\ */
    (void)sigaction(SIGWINCH, &sa, NULL);

    /* Writing to a closed socket must return EPIPE, not kill us. */
    struct sigaction ign;
    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    (void)sigaction(SIGPIPE, &ign, NULL);
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s server <port>\n"
            "  %s client <host> <port>\n"
            "  %s passphrase             print a new random passphrase\n",
            prog, prog, prog);
}

int main(int argc, char *argv[])
{
    if(argc < 2)
    {
        usage(argv[0]);
        return 1;
    }

    if(strcmp(argv[1], "passphrase") == 0 && argc == 2)
        return passphrase_generate();

    if(!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
    {
        fprintf(stderr, "%s needs an interactive terminal on stdin and stdout.\n", argv[0]);
        return 1;
    }

    /* A core dump would write the passphrase and session keys to disk. */
    const struct rlimit no_core = {0, 0};
    (void)setrlimit(RLIMIT_CORE, &no_core);

    int rc;
    ui_init();
    setup_signal_handlers();

    if(strcmp(argv[1], "server") == 0 && argc == 3)
    {
        rc = run_server(argv[2]);
    }
    else if(strcmp(argv[1], "client") == 0 && argc == 4)
    {
        rc = run_client(argv[2], argv[3]);
    }
    else
    {
        usage(argv[0]);
        rc = 1;
    }

    ui_shutdown();
    return rc;
}
