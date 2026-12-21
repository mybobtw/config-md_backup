#include <stdio.h>
#include <time.h>
int main(void) {
    char b[32];
    time_t t = time(0);
    struct tm* l = localtime(&t);
    if (!l || !strftime(b, sizeof b, "%Y%m%d_%H%M%S", l)) return 1;
    puts(b);
    return 0;
}
