#pragma once
// Bounded lock-free single-producer/single-consumer ring buffer.
// Exactly one thread may call push(), exactly one other may call pop().
// See docs/adr/0001-thread-communication.md for why this is used instead of
// a mutex/condvar queue.
#include <atomic>
#include <cstddef>
#include <deque>
#include <utility>
#include <vector>

namespace sa {

template <class T>
class SpscQueue {
 public:
  explicit SpscQueue(size_t capacity_pow2) : mask_(capacity_pow2 - 1), buf_(capacity_pow2) {}

  // Returns false (leaving `v` untouched) when full.
  bool push(T&& v) {
    const size_t h = head_.load(std::memory_order_relaxed);
    const size_t t = tail_.load(std::memory_order_acquire);
    if (h - t == buf_.size()) return false;
    buf_[h & mask_] = std::move(v);
    head_.store(h + 1, std::memory_order_release);
    return true;
  }

  bool pop(T& out) {
    const size_t t = tail_.load(std::memory_order_relaxed);
    const size_t h = head_.load(std::memory_order_acquire);
    if (t == h) return false;
    out = std::move(buf_[t & mask_]);
    tail_.store(t + 1, std::memory_order_release);
    return true;
  }

  size_t capacity() const { return buf_.size(); }

 private:
  const size_t mask_;
  std::vector<T> buf_;
  alignas(64) std::atomic<size_t> head_{0};  // written by producer
  alignas(64) std::atomic<size_t> tail_{0};  // written by consumer
};

// Producer-side wrapper: control messages (join/leave, reliable sends) must
// never be lost, so when the ring is full they wait in a producer-local deque
// and are retried on the next flush().
template <class T>
class Outbox {
 public:
  explicit Outbox(SpscQueue<T>& q) : q_(q) {}
  void send(T&& v) {
    if (pending_.empty() && q_.push(std::move(v))) return;
    pending_.push_back(std::move(v));
  }
  // For droppable messages: never queues behind the backlog; false = dropped.
  bool try_send(T&& v) { return pending_.empty() && q_.push(std::move(v)); }
  void flush() {
    while (!pending_.empty()) {
      if (!q_.push(std::move(pending_.front()))) return;
      pending_.pop_front();
    }
  }
  size_t backlog() const { return pending_.size(); }

 private:
  SpscQueue<T>& q_;
  std::deque<T> pending_;
};

}  // namespace sa
