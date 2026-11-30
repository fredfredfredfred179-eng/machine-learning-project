#include "client_copy_ui.h"
#include <signal.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [IPv4 address]\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    return client_copy_ui_run(argc == 2 ? argv[1] : "127.0.0.1");
}
