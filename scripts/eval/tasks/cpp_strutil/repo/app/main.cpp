#include <cstdio>

#include "strutil.hpp"

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) std::printf("%s\n", strutil::trim(argv[i]).c_str());
}
