#include "cotamer/cotamer.hh"
#include <iterator>
#include <memory>
#include <fcntl.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;

namespace cotamer {

#if COTAMER_STATS
statistics stats;
#endif


inline void driver::migrate_wake() {
    int wakefd = wakefd_.load(std::memory_order_seq_cst);
    if (wakefd >= 0) {
#if COTAMER_USE_KQUEUE
        struct kevent ev;
        EV_SET(&ev, -1, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);
        kevent(wakefd, &ev, 1, nullptr, 0, nullptr);
#elif COTAMER_USE_EPOLL
        uint64_t val = 1;
        ssize_t nw = ::write(wakefd, &val, sizeof(val));
        (void) nw;
#else
        // a full pipe already has a wake pending
        char c = 0;
        ssize_t nw = ::write(wakefd, &c, 1);
        (void) nw;
#endif
    }
}

// migrate_asap, migrate_fd_close
//    Wake the driver while holding its lock. Once we unlock, the driver can
//    process the migrated work, exit its loop, and be destroyed, closing the
//    wake fd (and freeing `wakefd_`) under us. If `df_nonempty` is already
//    set, an earlier migration's wake is still pending (it was also written
//    under the lock), so skip the syscall.

void driver::migrate_asap(detail::event_handle eh) {
    auto df = lock();
    migrate_.emplace_back(std::move(eh));
    if (!(df & df_nonempty)) {
        migrate_wake();
    }
    unlock(df | driver::df_nonempty);
}

void driver::migrate_fd_close(int base_fd) {
    auto df = lock();
    migrate_fd_close_.emplace_back(base_fd);
    if (!(df & df_nonempty)) {
        migrate_wake();
    }
    unlock(df | driver::df_nonempty);
}


// driver methods

thread_local std::unique_ptr<driver> driver::current{new driver};
std::atomic<bool> driver::global_real_time;

driver::driver()
    : virtual_epoch_(std::chrono::system_clock::from_time_t(1634070069)),
      real_time_(global_real_time.load(std::memory_order_relaxed)) {
}

driver::~driver() {
    if (!asap_.empty()
        || !timed_.empty()
        || fds_.has_update()
        || nfdctl_ != 0
        || lock_.load(std::memory_order_relaxed)
        || guard_count_ > 0
        || !keepalives_.empty()
        || signals_) {
        // Clear any remaining events and coroutines
        clear();
        loop();
    }
    if (signals_) {
        close_signals();
    }
    fds_.deref_all(this);
    if (internal_wakefd_ >= 0) {
        ::close(internal_wakefd_);
    }
    if (pollfd_ >= 0) {
        ::close(pollfd_);
    }
}

bool driver::loop(looptype lt) {
    detail::fd_batch fdb;

    while (true) {
        // import migrated tasks and fd close events
        if (lock_.load(std::memory_order_relaxed) != 0) {
            finish_migrate();
        }

        // trigger events for delivered signals
        if (signals_) {
            deliver_signals();
        }

        // process an aliquot of asap and migrated tasks
        for (size_t n = asap_quota; n != 0 && !asap_.empty(); --n) {
            auto eh = std::move(asap_.front());
            asap_.pop_front();
            trigger_all(eh);
            step_time();
        }

        // remove dead keepalives
        while (!keepalives_.empty() && keepalives_.back()->triggered()) {
            keepalives_.pop_back();
        }

        // if clearing, empty fds, keepalives, and timeouts
        if (clearing()) {
            process_clearing();
        }

        // register changes in interested file descriptor set
        while (auto fdu = fds_.pop_update()) {
            apply_fd_update(fdb, *fdu);
        }

        // exit if nothing to do
        timed_.cull();
        if (asap_.empty()
            && timed_.empty()
            && nfdctl_ == 0
            && !lock_.load(std::memory_order_relaxed)
            && guard_count_ == 0
            && keepalives_.empty()
            && (!signals_ || !cull_signals())) {
            clear_generation_ += clear_generation_ & 1;
            return false;
        }

        // compute timeout
        duration timeout;
        if (!asap_.empty()
            || !real_time_
            || lock_.load(std::memory_order_relaxed)
            || lt == looptype::poll
            || clearing()) {
            timeout = duration::zero();
        } else if (!timed_.empty()) {
            timeout = timed_.top_time() - steady_now();
        } else {
            timeout = duration(1h);
        }

        // block or poll for file descriptor events
        bool had_fd_event = false;
        if (nfdctl_ == 0 && timeout <= duration::zero()) {
            fdb.clear(pollfd_);
        } else {
            // call kqueue/epoll/poll, process batch of returned events
            had_fd_event = watch_fds(fdb, timeout);
        }

        // update time
        if (real_time_) {
            snow_ = steady_now();
        } else if (!timed_.empty()
                   && asap_.empty()
                   && !had_fd_event) {
            // jump to the next timer, but never backwards (the top timer
            // may already be due)
            snow_ = std::max(snow_, timed_.top_time());
        }

        // process timers
        while (!timed_.empty()
               && timed_.top_time() <= snow_) {
            auto eh = std::move(timed_.top());
            timed_.pop();
            trigger_all(eh);
            step_time();
        }

        // exit if polling
        if (lt == looptype::poll) {
            return true;
        }
    }
}

// Run the coroutines of this driver that wait on events posted to
// `triggering_`, in the order posted.
void driver::finish_triggering() {
    while (!triggering_.empty()) {
        auto eh = std::move(triggering_.front());
        triggering_.pop_front();
        while (auto coh = eh->driver_trigger(this)) {
            coh();
        }
    }
}

void driver::finish_migrate() {
    std::vector<detail::event_handle> migrate;
    std::vector<int> migrate_fd_close;

    uint32_t flags = lock();
    migrate_.swap(migrate);
    migrate_fd_close_.swap(migrate_fd_close);
    unlock(flags & ~df_nonempty);

    std::move(migrate.begin(), migrate.end(), std::back_inserter(asap_));
    for (auto base_fd : migrate_fd_close) {
        notify_close(base_fd);
    }
}

void driver::clear() {
    clear_generation_ |= 1;
}

void driver::process_clearing() {
    assert(clearing());
    keepalives_.clear();
    guard_count_ = 0;

    // trigger all fd events (but coroutines throw rather than running)
    int fd = -1;
    while (auto fdu = fds_.next_known(fd)) {
        fd = fdu->fd;
        auto wix = fds_.take_watch_list(fd, fdevent::all, 0);
        while (wix) {
            trigger_all(fds_.pop_watch_list_event(wix));
        }
    }

    // trigger all timers (but coroutines throw rather than running)
    while (!timed_.empty()) {
        auto eh = std::move(timed_.top());
        timed_.pop();
        trigger_all(eh);
    }
    // trigger all signal events
    if (signals_) {
        deliver_signals(true);
    }
}

// Return a cleared driver to its initial state. The driver object itself is
// reused, so pointers to it held by coroutines and guards stay valid.
void driver::reinitialize() {
    if (signals_) {
        close_signals();
    }
    virtual_epoch_ = std::chrono::system_clock::from_time_t(1634070069);
    snow_ = steady_time_point{};
    real_time_ = global_real_time.load(std::memory_order_relaxed);
}

void reset() {
    auto drv = driver::current.get();
    drv->clear();
    drv->loop();
    drv->reinitialize();
}


// task functions

namespace detail {

bool task_promise_base::resolve() {
    auto handle = base_handle();
    while (true) {
        if (handle.done()) {
            // coroutine has completed (NB resolving_ will be true:
            // task_final_awaiter set it)
            return true;
        }
        if (!resolving_) {
            // coroutine has not reached a resolution point
            return false;
        }
        if (forwarded_) {
            // this task was returned from cot::forward(), but co_await has
            // not linked another task to it; it cannot be resolved yet
            return false;
        }
        // a task can be resolved only on its home driver
        if (home_ != driver::current.get()) {
            fatal(cotamer_errc::cross_driver_await);
        }
        // move past resolution point and clear stale resolution event
        resolving_ = false;
        resolution_ = nullptr;
        // Once any cot::forward()ed awaitee has resolved, run this task to see
        // if it can complete past its resolution point.
        if (!forward_ || forward_->resolve()) {
            in_resolve_ = true;
            handle();
            in_resolve_ = false;
        }
    }
}

// detach - let the coroutine run to completion on its own; it is destroyed
// when it completes, or now if it is waiting at a resolution point

void task_promise_base::detach() {
    // a task cannot be detached while a coroutine or combinator awaits it
    if (awaiter_) {
        fatal(cotamer_errc::empty_await);
    }
    detached_ = true;
    if (resolving_) {
        base_handle().destroy();
    }
}

}


// event functions

std::string event::debug_info() const {
    return std::format("#<event {}{}>", static_cast<void*>(handle().get()),
                       triggered() ? " triggered" : "");
}


// mutex functions

inline bool mutex::allow(bool is_shared, latch_type l) const noexcept {
    return is_shared ? !(l & mf_lock_excl) : l < mf_lock_excl;
}

inline auto mutex::notify_locked(latch_type l) -> latch_type {
    while (!waiters_.empty()) {
        auto& fw = waiters_.front();
        auto ef = fw->relaxed_flags();
        // Every request leaves the queue triggered, so nothing can be left
        // waiting on one. A request that is already triggered is dead: its
        // guard let go of it, or it was triggered by hand.
        if (ef & detail::ef_triggered) {
            // skip
        } else if ((ef & detail::ef_mutex_droppable)
                   && fw->refcount_.load(std::memory_order_relaxed) <= 2) {
            // Abandoned: only `waiters_` and its guard refer to this
            // droppable request, so every copy of the event `guard.lock()`
            // returned is gone. Trigger it without a grant.
            fw->trigger();
        } else {
            bool fws = !!(ef & detail::ef_mutex_shared);
            if (!allow(fws, l)) {
                break;
            }
            // Grant the lock: trigger the request and mark it granted in one
            // step. Another trigger can get there first, by hand or from the
            // request’s guard giving up; it grants nothing.
            ef = fw->untriggered_lock();
            if (!(ef & detail::ef_triggered)
                && fw->trigger_unlock(ef | detail::ef_mutex_granted)) {
                l += fws ? mf_lock_shared : mf_lock_excl;
            }
        }
        waiters_.pop_front();
    }
    return l;
}

uintptr_t mutex::lock_impl(bool shared, bool droppable) {
    latch_type l = latch();
    // usually nobody is waiting; keep that path short
    if (!waiters_.empty()) {
        l = notify_locked(l);
    }
    uintptr_t pending;
    if (waiters_.empty() && allow(shared, l)) {
        l += shared ? mf_lock_shared : mf_lock_excl;
        pending = 1;
    } else {
        auto f = detail::ef_empty
            | detail::efk_mutex
            | (shared ? detail::ef_mutex_shared : 0)
            | (droppable ? detail::ef_mutex_droppable : 0);
        auto eb = new detail::event_body(f);
        waiters_.push_back(detail::event_handle{eb});
        // Count the reference in the returned `pending` and, for a droppable
        // request, the one in the event the caller will hand out. That one
        // must be counted before the latch is released, or `notify_locked`
        // on another thread could take the request for abandoned.
        eb->ref(droppable ? 2 : 1);
        pending = reinterpret_cast<uintptr_t>(eb);
    }
    unlatch(l);
    return pending;
}

void mutex::unlock_impl(bool shared) {
    latch_type l = latch();
    // Unlocking a mutex that is not locked in this mode would corrupt it.
    if (shared ? l < mf_lock_shared : l != mf_lock_excl) {
        detail::fatal(cotamer_errc::bad_unlock);
    }
    l = notify_locked(l - (shared ? mf_lock_shared : mf_lock_excl));
    unlatch(l);
}

// Give up a guard’s claim on the mutex. `pending` is the guard’s `pending_`:
// 0, 1, or an `event_body*` the guard holds a reference to, which this
// function takes over. `shared` says what to do with a lock the guard holds:
// unlock it in exclusive (0) or shared (1) mode, or keep it (-1). Returns
// true iff the caller still holds the mutex.
//
// Triggering a request settles it. The mutex grants a request by triggering
// it with `ef_mutex_granted` set, so the trigger here either finds the
// request granted already, or gets there first: then the request is dead,
// anyone still waiting on its event wakes, and the mutex will skip it. The
// event’s own lock decides which, so the mutex’s latch is not needed for
// that.
bool mutex::drop_request(uintptr_t pending, int shared) {
    if (pending > 1) {
        detail::event_handle request{reinterpret_cast<detail::event_body*>(pending)};
        request->trigger();
        if (!(request->relaxed_flags() & detail::ef_mutex_granted)) {
            // let the mutex move past the dead request
            latch_type l = latch();
            l = notify_locked(l);
            unlatch(l);
            return false;
        }
    } else if (pending == 0) {
        return false;
    }
    if (shared < 0) {
        return true;
    }
    shared > 0 ? unlock_p<true>() : unlock_p<false>();
    return false;
}


// Error functions

cotamer_error::cotamer_error(cotamer_errc ec)
    : std::logic_error(message(ec)), errc_(ec) {
}

constexpr const char* cotamer_error::message(cotamer_errc ec) noexcept {
    switch (ec) {
    case cotamer_errc::cross_driver_await:
        return "cannot co_await a task created on a different driver";
    case cotamer_errc::empty_await:
        return "invalid co_await on empty/detached task";
    case cotamer_errc::unreachable:
        return "executing unreachable code";
    case cotamer_errc::bad_unlock:
        return "unlocking a mutex that is not locked";
    default:
        return "unknown cotamer error";
    }
}

void detail::fatal(cotamer_errc ec) noexcept {
    // Call `std::terminate` with a `cotamer_error` active, so the terminate
    // handler can report it
    try {
        throw cotamer_error(ec);
    } catch (...) {
        std::terminate();
    }
}

}
