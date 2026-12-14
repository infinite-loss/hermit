// Fixed-capacity FIFO ring buffer.
#pragma once

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ring {

template <class T>
class RingBuffer {
 public:
  explicit RingBuffer(std::size_t capacity) : slots_(capacity) {
    if (capacity == 0) throw std::invalid_argument("capacity must be positive");
  }
  bool push(const T& v) { return emplace(v); }
  bool push(T&& v) { return emplace(std::move(v)); }
  void push_overwrite(const T& v) { if (full()) pop(); emplace(v); }
  void push_overwrite(T&& v) { if (full()) pop(); emplace(std::move(v)); }
  std::optional<T> pop() {
    if (empty()) return std::nullopt;
    std::optional<T> out(std::move(*slots_[head_]));
    slots_[head_].reset();
    head_ = (head_ + 1) % slots_.size();
    --size_;
    return out;
  }
  const T& front() const {
    if (empty()) throw std::out_of_range("ring buffer is empty");
    return *slots_[head_];
  }
  std::size_t size() const { return size_; }
  std::size_t capacity() const { return slots_.size(); }
  bool empty() const { return size_ == 0; }
  bool full() const { return size_ == slots_.size(); }
  void clear() { while (pop()) {} }

 private:
  template <class U>
  bool emplace(U&& v) {
    if (full()) return false;
    slots_[(head_ + size_) % slots_.size()].emplace(std::forward<U>(v));
    ++size_;
    return true;
  }
  std::vector<std::optional<T>> slots_;
  std::size_t head_ = 0, size_ = 0;
};

}  // namespace ring
