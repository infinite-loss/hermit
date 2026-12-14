set -e
rm -rf /tmp/hidden_strutil_build
cmake -S . -B /tmp/hidden_strutil_build -DCMAKE_BUILD_TYPE=Debug >/dev/null
cmake --build /tmp/hidden_strutil_build >/dev/null
LIB=$(find /tmp/hidden_strutil_build -name 'libstrutil.a' | head -1)
g++ -std=c++20 -Wall -Iinclude hidden_test_strutil.cpp "$LIB" -o /tmp/hidden_strutil
/tmp/hidden_strutil
OUT=$(/tmp/hidden_strutil_build/slug "Hello World" "  C++ Rocks! ")
test "$OUT" = "$(printf 'hello-world\nc-rocks')" || { echo "slug app printed: $OUT"; exit 1; }
echo "app ok"
