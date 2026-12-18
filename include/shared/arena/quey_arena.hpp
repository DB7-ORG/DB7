#pragma once

#include "shared/managed_pointer.hpp"
#include <memory_resource>
#include <type_traits>
#include <utility>
#include <vector>

namespace db7 {

/**
 * Owns every object created through New(), and destroys them all at once when the arena dies.
 * Use one per query. Objects must not be deleted by hand.
 */
class QueryArena {
private:
  struct Cleanup {
    void *object;
    void (*destroy)(void *);
  };

private:
  std::pmr::monotonic_buffer_resource memory_;
  std::vector<Cleanup> cleanups_;

public:
  QueryArena() = default;
  QueryArena(const QueryArena &) = delete;
  QueryArena &operator=(const QueryArena &) = delete;

  ~QueryArena() {
    // Reverse order, so an object may use ones created before it in its destructor.
    for (auto it = cleanups_.rbegin(); it != cleanups_.rend(); ++it) { it->destroy(it->object); }
  }

  template <typename T, typename... Args>
  ManagedPointer<T> New(Args &&...args) {
    void *memory = memory_.allocate(sizeof(T), alignof(T));
    T *object = new (memory) T(std::forward<Args>(args)...);
    if constexpr (!std::is_trivially_destructible_v<T>) {
      cleanups_.push_back({object, [](void *p) { static_cast<T *>(p)->~T(); }});
    }
    return ManagedPointer<T>(object);
  }
};

} // namespace db7