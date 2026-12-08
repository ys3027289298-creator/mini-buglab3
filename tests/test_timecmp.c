#include <stdio.h>
#include "timecmp.h"

int main(void) {
    setbuf(stdout, NULL);
    ts_t a = {2026, 3, 5, 10, 0, 0};
    ts_t b = {2026, 3, 5, 10, 0, 30};
    printf("timecmp: same year, a before b=%d (expect 1)\n", ts_before(&a, &b));
    ts_t c = {2026, 12, 31, 23, 59, 59};
    ts_t d = {2027, 1, 1, 0, 0, 0};
    printf("timecmp: year diff, c before d=%d (expect 1)\n", ts_before(&c, &d));
    return 0;
}
