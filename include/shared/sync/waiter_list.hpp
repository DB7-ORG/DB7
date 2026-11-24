#pragma once

#include <atomic>
#include <condition_variable>

namespace db7::shared {

struct Waiter {
  Waiter *next = nullptr;
  void (*wake_fn)(Waiter *) = nullptr;
  void Wake() { wake_fn(this); }
};

class WaitList {
  std::atomic<Waiter *> head_{nullptr}; // nullptr = empty. No sentinel, no Reset.

public:
  void Push(Waiter *w) {
    Waiter *h = head_.load(std::memory_order_relaxed);
    do {
      w->next = h;
    } while (
        !head_.compare_exchange_weak(h, w, std::memory_order_seq_cst, std::memory_order_relaxed));
  }

  void Signal() {
    if (head_.load(std::memory_order_seq_cst) == nullptr) return; // fast path: nobody parked
    Waiter *w = head_.exchange(nullptr, std::memory_order_seq_cst);
    while (w) {
      Waiter *next = w->next;
      w->Wake();
      w = next;
    }
  }
};

struct BlockingWaiter : Waiter {
  std::mutex m;
  std::condition_variable cv;
  bool signaled = false;

  BlockingWaiter() {
    wake_fn = [](Waiter *w) {
      auto *t = static_cast<BlockingWaiter *>(w);
      std::lock_guard lk(t->m);
      t->signaled = true;
      t->cv.notify_one();
    };
  }
};

inline thread_local BlockingWaiter tls_waiter;

template <class ParkFn>
inline void BlockOn(ParkFn park) {
  BlockingWaiter &w = tls_waiter;
  if (!park(&w)) return;
  std::unique_lock lk(w.m);
  w.cv.wait(lk, [&] { return w.signaled; });
  w.signaled = false;
}

} // namespace db7::shared