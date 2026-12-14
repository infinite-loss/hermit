#include "test.hpp"
int main(int argc, char** argv) { return hermit::test::runAll(argc > 1 ? argv[1] : ""); }
