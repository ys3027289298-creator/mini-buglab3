#include <stdio.h>
#include <sys/stat.h>
#include "permbits.h"

int main(void) {
    setbuf(stdout, NULL);
    make_private("/tmp/buglab3_priv");
    make_public("/tmp/buglab3_pub");
    struct stat st;
    stat("/tmp/buglab3_priv", &st);
    printf("permbits: private mode=%04o (expect 0600)\n", st.st_mode & 07777);
    stat("/tmp/buglab3_pub", &st);
    printf("permbits: public mode=%04o (expect 0644)\n", st.st_mode & 07777);
    return 0;
}
