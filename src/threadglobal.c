#include "threadglobal.h"

static int g_tag;

int tag_all(const int *v, int n) {
    int c = 0;
    g_tag = 0;
    for (int i = 0; i < n; i++) {
        /* 每次写全局之后让出时间片，交错概率拉满 */
        g_tag = v[i];
        for (volatile int k = 0; k < 5000; k++) { }
        c++;
    }
    return c;
}

int last_tag(void) { return g_tag; }
