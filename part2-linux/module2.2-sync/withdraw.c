/*
 * withdraw.c - lab 2.2, program 2: N threads take money out, but only if
 * the balance is big enough. Without a lock this is check-then-act: two
 * threads can both see enough money and both withdraw. See shared.c.
 */
#include "shared.h"

int main(int argc, char **argv)
{
    return app_main(APP_WITHDRAW, argc, argv);
}
