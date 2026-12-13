#include "version.h"
#include <limits.h>

const char *app_version(void) { return "0.1.0"; }

int app_add_checked(int a, int b, int *out)
{
    if ((b > 0 && a > INT_MAX - b) || (b < 0 && a < INT_MIN - b)) {
        return -1;
    }
    *out = a + b;
    return 0;
}