#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "version.h"

int main(void)
{
    int r = 0;
    assert(strcmp(app_version(), "0.1.0") == 0);
    assert(app_add_checked(2, 3, &r) == 0 && r == 5);
    assert(app_add_checked(INT_MAX, 1, &r) == -1);
    assert(app_add_checked(INT_MIN, -1, &r) == -1);
    puts("test_version: ok");
    return 0;
}