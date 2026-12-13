/* Portable code lives in lib/: no QNX headers, so it is unit-tested on the host with gcc + sanitizers. */
#ifndef APP_VERSION_H
#define APP_VERSION_H
const char *app_version(void);
int app_add_checked(int a, int b, int *out); /* returns 0 on success, -1 on overflow */
#endif