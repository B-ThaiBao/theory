#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    long n = strtol(argc > 1 ? argv[1] : "42", NULL, 10);
    printf("n = %ld\n", n);
    return 0;
}
