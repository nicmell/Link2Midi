#include "allocation-count.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <new>

namespace link2midi::tests {

AllocationCount &allocationsOfThisThread() {
  thread_local AllocationCount allocations;
  return allocations;
}

} // namespace link2midi::tests

// The replacements stay out of the files that include Link: clang-analyzer
// inlines them there, and reports a false overflow in a placement new of asio.
// libc++ names the parameters __sz and __p, which the naming rules refuse.
// NOLINTBEGIN(readability-inconsistent-declaration-parameter-name)
#if __has_warning("-Wallocator-wrappers")
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wallocator-wrappers"
#endif

void *operator new(std::size_t size) {
  auto &allocations = link2midi::tests::allocationsOfThisThread();
  if (allocations.counting) {
    ++allocations.count;
  }
  // operator new(0) returns a unique pointer, and malloc(0) can return null.
  // NOLINTNEXTLINE(cppcoreguidelines-no-malloc)
  void *memory = std::malloc(std::max<std::size_t>(size, 1));
  if (memory == nullptr) {
    throw std::bad_alloc{};
  }
  return memory;
}

// Without this form, AddressSanitizer on Linux gives its own, which Catch
// uses, and reports a mismatch when the operator delete below frees it.
void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc &) {
    return nullptr;
  }
}

void operator delete(void *memory) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory)
  std::free(memory);
}

void operator delete(void *memory, std::size_t) noexcept {
  ::operator delete(memory);
}

void operator delete(void *memory, const std::nothrow_t &) noexcept {
  ::operator delete(memory);
}

#if __has_warning("-Wallocator-wrappers")
#pragma clang diagnostic pop
#endif
// NOLINTEND(readability-inconsistent-declaration-parameter-name)
