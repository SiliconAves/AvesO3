#pragma once

#include <cstddef>
#include <cstdlib>
#include <memory>

#if defined(BOARD_HAS_PSRAM)
#include <esp_heap_caps.h>
#endif

// STL allocator that keeps the large AO3 library view in external RAM on
// PSRAM-capable boards while retaining ordinary heap allocation on C3 builds.
template <typename T>
class PsramAllocator {
 public:
  using value_type = T;

  PsramAllocator() noexcept = default;
  template <typename U>
  PsramAllocator(const PsramAllocator<U>&) noexcept {}

  T* allocate(std::size_t count) {
    if (count > static_cast<std::size_t>(-1) / sizeof(T)) std::abort();
    const std::size_t bytes = count * sizeof(T);
#if defined(BOARD_HAS_PSRAM)
    void* ptr = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    void* ptr = std::malloc(bytes);
#endif
    if (!ptr) std::abort();
    return static_cast<T*>(ptr);
  }

  void deallocate(T* ptr, std::size_t) noexcept {
#if defined(BOARD_HAS_PSRAM)
    heap_caps_free(ptr);
#else
    std::free(ptr);
#endif
  }

  template <typename U>
  struct rebind {
    using other = PsramAllocator<U>;
  };
};

template <typename T, typename U>
inline bool operator==(const PsramAllocator<T>&, const PsramAllocator<U>&) noexcept {
  return true;
}

template <typename T, typename U>
inline bool operator!=(const PsramAllocator<T>&, const PsramAllocator<U>&) noexcept {
  return false;
}
