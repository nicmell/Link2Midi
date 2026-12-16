#pragma once

#include <cstddef>

namespace link2midi::tests {

/// The calls of operator new on one thread while counting is on. The operator
/// new of allocation-count.cpp replaces the one of the standard library in the
/// whole test binary.
struct AllocationCount {
  bool counting = false;
  std::size_t count = 0;
};

/// The count of the calling thread.
AllocationCount &allocationsOfThisThread();

} // namespace link2midi::tests
