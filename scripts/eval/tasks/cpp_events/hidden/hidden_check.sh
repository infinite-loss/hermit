set -e
export ASAN_OPTIONS=detect_leaks=0
g++ -std=c++20 -Wall -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude hidden_test_bus.cpp src/bus.cpp -o /tmp/hidden_bus
/tmp/hidden_bus
g++ -std=c++20 -Wall -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude app/demo.cpp src/bus.cpp -o /tmp/hidden_demo
/tmp/hidden_demo > /tmp/demo.out
grep -q "greeted 5" /tmp/demo.out
test "$(grep -c 'sees' /tmp/demo.out)" -eq 5
