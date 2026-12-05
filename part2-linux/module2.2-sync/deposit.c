/*
 * deposit.c - lab 2.2, program 1: N threads put money into the shared
 * account file. Runs alongside withdraw, see shared.c for the actual work.
 *
 *   ./account_ctl init 1000
 *   ./deposit -t 4 -n 10 & ./withdraw -t 4 -n 10
 *   ./account_ctl verify
 */
#include "shared.h"

int main(int argc, char **argv)
{
    return app_main(APP_DEPOSIT, argc, argv);
}
