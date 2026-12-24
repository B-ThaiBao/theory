#include <cstdio>
#include <string>

int main(int argc, char **argv)
{
    int n = std::stoi(argc > 1 ? argv[1] : "42");
    std::printf("n = %d\n", n);
    return 0;
}
