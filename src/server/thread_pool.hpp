#pragma once
// Small fork-join thread pool used to serialize per-client snapshots in
// parallel. parallel_for() blocks until every chunk is done; the calling
// thread executes chunks too.
#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace sa {

class ThreadPool {
 public:
  using Fn = std::function<void(size_t begin, size_t end)>;

  explicit ThreadPool(size_t workers) {
    for (size_t i = 0; i < workers; ++i) threads_.emplace_back([this] { worker(); });
  }
  ~ThreadPool() {
    {
      std::lock_guard<std::mutex> lk(m_);
      stop_ = true;
    }
    cv_work_.notify_all();
    for (auto& t : threads_) t.join();
  }
  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  size_t workers() const { return threads_.size(); }

  void parallel_for(size_t count, const Fn& fn) {
    if (threads_.empty() || count < 2) {
      if (count > 0) fn(0, count);
      return;
    }
    const size_t parts = threads_.size() + 1;
    const size_t per = (count + parts - 1) / parts;
    const size_t chunks = (count + per - 1) / per;
    {
      std::lock_guard<std::mutex> lk(m_);
      fn_ = &fn;
      count_ = count;
      per_ = per;
      nchunks_ = chunks;
      next_ = 0;
      pending_ = chunks;
    }
    cv_work_.notify_all();
    run_chunks();
    std::unique_lock<std::mutex> lk(m_);
    cv_done_.wait(lk, [&] { return pending_ == 0; });
  }

 private:
  bool claim(size_t& b, size_t& e, const Fn*& fn) {
    std::lock_guard<std::mutex> lk(m_);
    if (next_ >= nchunks_) return false;
    const size_t c = next_++;
    b = c * per_;
    e = std::min(count_, b + per_);
    fn = fn_;
    return true;
  }
  void finish_one() {
    std::lock_guard<std::mutex> lk(m_);
    if (--pending_ == 0) cv_done_.notify_all();
  }
  void run_chunks() {
    size_t b, e;
    const Fn* fn;
    while (claim(b, e, fn)) {
      (*fn)(b, e);
      finish_one();
    }
  }
  void worker() {
    for (;;) {
      {
        std::unique_lock<std::mutex> lk(m_);
        cv_work_.wait(lk, [&] { return stop_ || next_ < nchunks_; });
        if (stop_) return;
      }
      run_chunks();
    }
  }

  std::vector<std::thread> threads_;
  std::mutex m_;
  std::condition_variable cv_work_, cv_done_;
  const Fn* fn_ = nullptr;
  size_t count_ = 0, per_ = 1, nchunks_ = 0, next_ = 0, pending_ = 0;
  bool stop_ = false;
};

}  // namespace sa
