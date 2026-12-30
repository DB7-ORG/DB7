#pragma once

#include "binder/binder_context.hpp"
#include "shared/managed_pointer.hpp"

#include <cstddef>

namespace db7::binder {

/**
 * Enters a new BinderContext inside `current`, and goes back to the old one when it's destroyed.
 * Also when an error is thrown, so `current` never points at a context that no longer exists.
 */
class ContextScope {
public:
  explicit ContextScope(ManagedPointer<BinderContext> &current)
      : current_(current), upper_(current), context_(current) {
    current_ = ManagedPointer(&context_);
  }
  ~ContextScope() { current_ = upper_; }

  ContextScope(const ContextScope &) = delete;
  ContextScope &operator=(const ContextScope &) = delete;

private:
  ManagedPointer<BinderContext> &current_;
  const ManagedPointer<BinderContext> upper_;
  BinderContext context_;
};

/** Hides the tables [begin, end) of a FROM until it's destroyed. See BinderContext::HideTables. */
class HiddenTablesScope {
public:
  HiddenTablesScope(ManagedPointer<BinderContext> context, size_t begin, size_t end)
      : context_(context) {
    context_->HideTables(begin, end);
  }
  ~HiddenTablesScope() { context_->ShowTables(); }

  HiddenTablesScope(const HiddenTablesScope &) = delete;
  HiddenTablesScope &operator=(const HiddenTablesScope &) = delete;

private:
  const ManagedPointer<BinderContext> context_;
};

} // namespace db7::binder
