/* QNX program (may use QNX headers). Built by scripts/build-qnx.ps1; run in the VM by vm/post_start.custom. */
#include <stdio.h>
#include <sys/utsname.h>
#include <unistd.h>
#include "version.h"

int main(void)
{
    struct utsname u;
    if (uname(&u) != 0) {
        return 1;
    }
    printf("smoke %s on %s %s %s, pid %d\n", app_version(), u.sysname, u.release, u.machine, (int)getpid());
    return 0;
}