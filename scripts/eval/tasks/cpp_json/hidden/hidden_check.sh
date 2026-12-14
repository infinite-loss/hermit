set -e
g++ -std=c++20 -Wall -fsanitize=address,undefined -Iinclude hidden_test_jsonstr.cpp src/jsonstr.cpp -o /tmp/hidden_json
/tmp/hidden_json
