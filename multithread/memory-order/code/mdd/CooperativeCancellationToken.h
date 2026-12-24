#pragma once

/* FD-7593 Phase 2 -- cooperative cancellation, injected rather than global.
 *
 * Cancel() only records the request. Nothing here pretends to abort an in-flight MD Core import;
 * observers check between packages, retries and phases (plan section C8). */

#include <atomic>

#include "../ports/CancellationToken.h"

namespace mdd::update::infra {

class CooperativeCancellationToken final : public CancellationToken {
public:
    bool IsCancelled() const override { return _cancelled.load(std::memory_order_acquire); }
    void Cancel() { _cancelled.store(true, std::memory_order_release); }

private:
    std::atomic<bool> _cancelled{ false };
};

/* For code paths that cannot be cancelled at all -- avoids a null check at every observation
 * point and avoids a global "never cancelled" singleton. */
class NeverCancelled final : public CancellationToken {
public:
    bool IsCancelled() const override { return false; }
};

} // namespace mdd::update::infra
