set -e
g++ -std=c++20 -Wall -Werror -fsanitize=address,undefined -Iinclude hidden_test_ring.cpp -o /tmp/hidden_ring
/tmp/hidden_ring
