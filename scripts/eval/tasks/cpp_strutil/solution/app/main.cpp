#include <cstdio>

#include "slug.hpp"

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) std::printf("%s\n", strutil::slugify(argv[i]).c_str());
}
