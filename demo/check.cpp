// The native half of the comparison in demo/test.mjs.
#include <cstdio>
#include <cstdlib>
#include "engine.cpp"
int main(int, char** argv) { std::printf("%.0f\n", check(std::atoi(argv[1]), std::atoi(argv[2]))); }
