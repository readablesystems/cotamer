#pragma once
#include <unistd.h>
#include <system_error>
#if defined(__x86_64__)
# include <xmmintrin.h>
#endif


// cotamer_impl.hh
//    This file defines the gory details of the Cotamer implementation,
//    including C++ coroutine machinery.

namespace cotamer {
namespace detail {

#if COTAMER_STATS
# define COTAMER_STAT_INCR(x) cotamer::stats.x.fetch_add(1, std::memory_order_relaxed)
#else
# define COTAMER_STAT_INCR(x)
#endif

// mark a listener as a quorum
constexpr uintptr_t lf_quorum = uintptr_t(1);

// event_body::flags_
constexpr uint32_t ef_quorum = 1;         // this is a quorum_event_body
constexpr uint32_t ef_lock = 2;           // locked
constexpr uint32_t ef_empty = 4;          // has no listeners
constexpr uint32_t ef_empty_members = 8;  // has no members
constexpr uint32_t ef_triggered = 16;     // has been triggered
constexpr uint32_t ef_want_interest = 32; // transitive quorum member has interest{}
constexpr uint32_t efk_user = 0;          // kind: user flags belong to the user
constexpr uint32_t efk_mutex = 64;        // kind: mutex request; see ef_mutex_*
constexpr uint32_t efk_fd = 128;          // kind: file event; flags hold ready fdevents
constexpr uint32_t efm_kind = 0xC0;       // mask of kinds (fixed at construction)
constexpr uint32_t ef_user = 256;         // first user flag
constexpr uint32_t ef_nuser = 4;          // number of user flags
constexpr uint32_t efm_user = 0xF00;      // mask of user flags
constexpr uint32_t efs_user = 8;          // shift to first user flag
constexpr uint32_t ef_interest = 65536;   // this quorum has 1 interest{}
                                          // (added once per interest{}; must be largest flag)

// event_body user flags for mutex requests (kind efk_mutex). A request that
// is triggered but not granted is dead: its guard let go of it, or it was
// triggered by hand.
constexpr uint32_t ef_mutex_shared = ef_user;         // wants shared access
constexpr uint32_t ef_mutex_droppable = ef_user << 1; // abandoned once only the mutex
                                                      // and its guard refer to it
constexpr uint32_t ef_mutex_granted = ef_user << 2;   // the mutex triggered it: its guard
                                                      // owns the lock

// exception thrown during driver::clearing()
struct clearing_exception {};

// terminate the program because of an unrecoverable programming error
[[noreturn]] void fatal(cotamer_errc ec) noexcept;

inline void spinlock_hint() {
#if defined(__x86_64__)
    _mm_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}

// fd_body
//    Reference-counted body for cotamer::fd. `ref_` counts `fd` references.
//    Drivers watching the fd (listed in `drivers_`) also maintain references.
//    When the last `fd` ref drops, the fd is closed, all associated events
//    are triggered, and the drivers remove it from their notifiers. The OS
//    fd is closed, and `fd_body` deleted, only after *all* references drop.

struct fd_body {
    std::atomic<int> fd_;
    int base_fd_;
    std::atomic<uint32_t> ref_ = 1;
    std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    bool unreferenced_ = false;             // no `fd` refers to us; under lock_
    small_vector<driver*, 1> drivers_;

    explicit fd_body(int raw) : fd_(raw), base_fd_(raw) {}
    fd_body(const fd_body&) = delete;
    fd_body(fd_body&&) = delete;
    fd_body& operator=(const fd_body&) = delete;
    fd_body& operator=(fd_body&&) = delete;
    ~fd_body() {
        if (base_fd_ >= 0) {
            ::close(base_fd_);
        }
    }

    inline int base_fileno() const noexcept {
        return base_fd_;
    }

    inline int fileno() const noexcept {
        return fd_.load(std::memory_order_relaxed);
    }

    inline void ref() noexcept {
        ref_.fetch_add(1, std::memory_order_relaxed);
    }

    inline void add_listener(driver* d) noexcept {
        lock();
        drivers_.push_back(d);
        unlock();
    }

    inline void remove_listener(driver* d) noexcept {
        lock();
        for (auto& dx : drivers_) {
            if (dx == d) {
                dx = drivers_.back();
                drivers_.pop_back();
                break;
            }
        }
        if (!drivers_.empty()) {
            unlock();
            return;
        }
        // The fd_body should be deleted when unreferenced.
        bool deletable = unreferenced_;
        // The OS fd should be closed if close was explicitly requested
        // (fd_ < 0) and the fd_body isn't registered on any driver
        // (drivers_.empty() -- this branch).
        int closable = fd_.load(std::memory_order_relaxed) < 0 ? base_fd_ : -1;
        if (closable >= 0) {
            base_fd_ = -1;
        }
        unlock();
        if (closable >= 0) {
            ::close(closable);
        }
        if (deletable) {
            delete this;
        }
    }

    inline void deref() noexcept {
        // The last reference has `ref_ == 1`; call `close(true)` (once) if we
        // are the last reference.
        if (ref_.load(std::memory_order_acquire) == 1
            || ref_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            close(true);
        }
    }

    inline void lock() {
        while (lock_.test_and_set(std::memory_order_acquire)) {
            spinlock_hint();
        }
    }

    inline void unlock() {
        lock_.clear(std::memory_order_release);
    }

    void close(bool because_deref);         // non-inline, in io.cc
};


// task_promise<T>
//    This structure is part of the C++ coroutine machinery. Coroutines don’t
//    actually use the stack for local variables; they can’t, because they can
//    suspend themselves and resume later. When a coroutine is first called, the
//    C++ runtime allocates a heap structure for the function’s locals. That
//    heap structure also contains this *promise*. The promise interface is
//    defined by the C++ language standard; the runtime calls its methods in
//    specific situations, such as when a `co_await` expression is evaluated.

// Generic coroutine functionality involving suspension, resumption, resolution,
// and interest is in the common `task_promise_base`, and we use functions like
// std::coroutine_handle::from_address() to obtain a task_promise_base without
// needing the precise type of the task. This is strictly speaking UB -- one can
// only call coroutine_handle<T>::from_address() if T is the actual promise type
// or void -- but it works on GCC and Clang when the actual promise type and the
// base type have the same alignment. We check the alignment with static_assert.

struct task_promise_base {
    bool detached_ = false;                // is this task detached?
    bool has_interest_ = false;            // has interest been requested?
    bool resolving_ = false;               // is task awaiting resolve{}?
    bool forwarded_ = false;               // is task subject to cot::forward()?
    bool in_resolve_ = false;              // is resolve() currently driving me?
    driver* home_;                         // coroutine home driver
    unsigned home_incarnation_;            // `home_->incarnation_` at creation
    unsigned home_loop_session_;           // `home_->loop_session()` at suspension
    event_handle resolution_;              // resolution event (lazily created)
    event_handle interest_;                // interest event (lazily created)
    uintptr_t awaiter_ = 0UL;              // coroutine/event awaiting me
    task_promise_base* awaiting_ = nullptr; // coroutine I am awaiting, if any
    task_promise_base* forward_ = nullptr; // awaited forward coroutine, if any
#if COTAMER_STATS
    std::string description_;              // applied by co_await describe(str)
#endif

    // if awaiter_ == 0UL: no known awaiter
    // otherwise, if (awaiter_ & 1UL) == 0: awaiter_ is coroutine address
    // otherwise, if (awaiter_ & 1UL) != 0: (awaiter_ & ~1UL) is event_body address

    inline task_promise_base()
        : home_(driver::current.get()),
          home_incarnation_(home_ ? home_->incarnation_ : 0) {
        COTAMER_STAT_INCR(promises_allocated);
    }
    inline ~task_promise_base() {
        // A task passed to a combinator by reference must not be destroyed
        // while the combinator is waiting on it.
        assert(!(awaiter_ & 1UL) && "task<T> destroyed while being awaited");
        // Break the links between an awaiting coroutine and its awaitee,
        // whichever is destroyed first. If the awaitee goes first, the
        // awaiting coroutine never resumes.
        if (awaiting_) {
            awaiting_->awaiter_ = 0;
        }
        clear_awaiter();
        COTAMER_STAT_INCR(promises_destroyed);
    }

    inline std::coroutine_handle<> base_handle() {
        return std::coroutine_handle<task_promise_base>::from_promise(*this);
    }
    template <typename T>
    static inline std::coroutine_handle<task_promise_base> convert_handle(std::coroutine_handle<task_promise<T>>);
    inline constexpr task_promise_base* awaiter() const noexcept {
        return awaiter_ & 1UL ? nullptr : reinterpret_cast<task_promise_base*>(awaiter_);
    }
    inline constexpr event_body* awaiter_event() const noexcept {
        return awaiter_ & 1UL ? reinterpret_cast<event_body*>(awaiter_ - 1UL) : nullptr;
    }
    inline constexpr task_promise_base* active_awaiter() const noexcept {
        auto* a = awaiter();
        while (a && a->forward_) {
            a = a->awaiter();
        }
        return a;
    }
    inline std::string description() const {
#if COTAMER_STATS
        if (!description_.empty()) {
            return description_;
        }
#endif
        return std::format("TP{{{:x}}}", reinterpret_cast<uintptr_t>(this));
    }

    inline event_handle& make_interest();
    inline event resolution();
    bool resolve();
    void detach();
    inline std::coroutine_handle<> prepare_awaiter(task_promise_base&);
    inline void clear_awaiter();
    inline void resolution_point();

    inline void set_loop_session() {
        // Remember the driver’s loop session, rounded up to even: a coroutine
        // that suspends while the driver is clearing may resume after clearing
        // completes.
        auto ls = home_->loop_session();
        home_loop_session_ = ls + (ls & 1);
    }
    inline bool check_loop_session() const {
        return home_->loop_session() == home_loop_session_;
    }

    // Coroutine functionality common to any task<T>:
    // - Behavior when coroutine starts (here, run eagerly):
    std::suspend_never initial_suspend() noexcept { return {}; }
    // - Handle `co_await E` for different `E` types:
    task_event_awaiter await_transform(event ev);
    template <bool shared>
    task_mutex_guard_awaiter<shared> await_transform(mutex_guard<shared> guard);
    inline task_mutex_guard_awaiter<false> await_transform(mutex&);
    inline task_event_awaiter await_transform(interest);
    inline interest_event_awaiter await_transform(interest_event);
    inline task_resolution_awaiter await_transform(struct resolve);
    template <typename Aw>
    Aw&& await_transform(Aw&& aw) noexcept { return std::forward<Aw>(aw); }
    // - Behavior after coroutine exits:
    task_final_awaiter final_suspend() noexcept;
};


template <typename T>
struct task_promise : public task_promise_base {
    // Functions required by the C++ runtime
    // - Initialize the task<T> return value that manages the coroutine:
    inline task<T> get_return_object() noexcept;
    // - Handle `co_return V` or throwing an exception in the coroutine:
    void return_value(T value) { result_.template emplace<1>(std::move(value)); }
    void unhandled_exception() noexcept { result_.template emplace<2>(std::current_exception()); }
    // - Export coroutine return value to `co_await`er:
    inline T result();

    std::variant<std::monostate, T, std::exception_ptr> result_;
};

template <typename T>
inline task<T> task_promise<T>::get_return_object() noexcept {
    static_assert(alignof(task_promise<T>) == alignof(task_promise_base));
    return task<T>{std::coroutine_handle<task_promise<T>>::from_promise(*this)};
}

template <typename T>
T task_promise<T>::result() {
    if (result_.index() == 2) {
        std::rethrow_exception(std::move(std::get<2>(result_)));
    }
    return std::move(std::get<1>(result_));
}


// task_promise<void>
//    Similar, but no value is returned.

template <>
struct task_promise<void> : public task_promise_base {
    inline task<void> get_return_object() noexcept;
    void return_void() noexcept { }
    void unhandled_exception() noexcept { exception_ = std::current_exception(); }
    void result() {
        if (exception_) {
            std::rethrow_exception(std::move(exception_));
        }
    }

    std::exception_ptr exception_;
};

inline task<void> task_promise<void>::get_return_object() noexcept {
    static_assert(alignof(task_promise<void>) == alignof(task_promise_base));
    return task<void>{std::coroutine_handle<task_promise<void>>::from_promise(*this)};
}

template <typename T>
inline std::coroutine_handle<task_promise_base> task_promise_base::convert_handle(std::coroutine_handle<task_promise<T>> handle) {
    static_assert(alignof(task_promise<T>) == alignof(task_promise_base));
    return std::coroutine_handle<task_promise_base>::from_promise(handle.promise());
}


// task_awaiter<T>
//    This structure is also part of the C++ coroutine machinery. “Awaiter”
//    objects are created as part of `co_await` expression evaluation; the
//    C++ runtime calls their methods to determine whether to suspend, how
//    to handle a suspension (including what to run next), and how to resume.
//
//    task_awaiter<T> awaits a task. We also define task_final_awaiter,
//    which handles the implicit final suspension when a coroutine completes;
//    task_event_awaiter, which awaits an event; and a few others.

template <typename T>
struct task_awaiter {
    // - Return true if `co_await` should not suspend
    bool await_ready() noexcept {
        return awaitee_.done() || awaitee_.promise().resolve();
    }
    // - Suspend this coroutine and return the next coroutine to execute
    template <typename U>
    std::coroutine_handle<> await_suspend(std::coroutine_handle<task_promise<U>> awaiter) {
        static_assert(alignof(task_promise<U>) == alignof(task_promise_base));
        return awaitee_.promise().prepare_awaiter(awaiter.promise());
    }
    // - Resume this coroutine, returning the `co_await` expression’s result
    T await_resume() {
        awaitee_.promise().clear_awaiter();
        return awaitee_.promise().result();
    }

    std::coroutine_handle<task_promise<T>> awaitee_;
};


// Awaiter for the implicit final suspension when a coroutine completes.
struct task_final_awaiter {
    bool await_ready() noexcept {
        return false;
    }
    template <typename T>
    inline std::coroutine_handle<> await_suspend(std::coroutine_handle<task_promise<T>> self) noexcept;
    void await_resume() noexcept {
    }
};

inline task_final_awaiter task_promise_base::final_suspend() noexcept {
    return {};
}


// Awaiter for `cot::resolve{}`.
struct task_resolution_awaiter {
    bool await_ready() noexcept {
        return false;
    }
    template <typename T>
    inline std::coroutine_handle<> await_suspend(std::coroutine_handle<task_promise<T>> self) noexcept {
        auto& p = self.promise();
        if (p.active_awaiter()) {
            // someone actively wants our value, so keep running
            return self;
        }
        p.resolution_point();
        if (p.detached_) {
            self.destroy();
        }
        return std::noop_coroutine();
    }
    void await_resume() noexcept {
    }
};

inline task_resolution_awaiter task_promise_base::await_transform(struct resolve) {
    return task_resolution_awaiter{};
}


// Awaiter for `cot::describe{}`.
struct describe_task_awaiter {
    bool await_ready() noexcept { return false; }
    template <typename T>
    inline std::coroutine_handle<> await_suspend(std::coroutine_handle<task_promise<T>> self) noexcept {
#if COTAMER_STATS
        self.promise().description_ = description_;
#endif
        return self;
    }
    void await_resume() noexcept { }

    std::string description_;
};


// make_event: converts combinator arguments into events. Accepts events
// (and types convertible to event) and `interest{}`.

template <typename T>
inline constexpr bool always_false_v = false;

template <typename T>
requires (!std::is_convertible_v<T&&, event>)
inline event make_event(T&&) {
    static_assert(always_false_v<T>,
                  "any(), all(), and attempt() take events or interest{}; "
                  "to wait for a task, use first(), race(), or attempt(task, ...)");
    return event();
}

inline event& make_event(event& ev) {
    return ev;
}

inline event make_event(const event& ev) {
    return ev;
}

inline event&& make_event(event&& ev) {
    return std::move(ev);
}

inline event make_event(interest);


// event_body
//    The heap-allocated state behind an event. Managed by reference-counted
//    event_handle smart pointers. Each event_body has a list of *listeners*
//    (coroutines or quorum bodies) that are notified when the event triggers.
//
//    Event bodies can be accessed concurrently from multiple threads, and are
//    protected by a lock bit  in `flags_`. Difficulties arise with quorum
//    events: sometimes a member of a quorum event needs to lock its quorum, and
//    sometimes a quorum needs to lock its members. Deadlock is avoided because
//    when a quorum locks its members, it gives up trying as soon as member
//    becomes triggered. Logic in trigger_unlock() and around reference counts
//    ensures everything works out.

struct event_body {
    inline event_body(uint32_t f = ef_empty)
        : flags_(f) {
        assert(f & ef_empty);
        COTAMER_STAT_INCR(events_allocated);
    }
    inline ~event_body() {
        COTAMER_STAT_INCR(events_destroyed);
    }
    event_body(const event_body&) = delete;
    event_body(event_body&&) = delete;
    event_body& operator=(const event_body&) = delete;
    event_body& operator=(event_body&&) = delete;

    void ref(uint32_t n = 1) noexcept {
        refcount_.fetch_add(n, std::memory_order_relaxed);
    }

    uint32_t relaxed_flags() const noexcept {
        return flags_.load(std::memory_order_relaxed);
    }

    void set_flags([[maybe_unused]] uint32_t kind, uint32_t userf) {
        assert(kind == (relaxed_flags() & efm_kind) && !(userf & ~efm_user));
        while (true) {
            // wait for any lock holder, whose unlock() would overwrite us
            uint32_t flags = relaxed_flags();
            if ((flags & ef_lock) == 0
                && flags_.compare_exchange_weak(flags, (flags & ~efm_user) | userf, std::memory_order_relaxed)) {
                return;
            }
            spinlock_hint();
        }
    }

    // This event can be garbage collected: it has triggered, or it has no
    // listeners and no other references.
    bool empty() const noexcept {
        auto f = relaxed_flags();
        return (f & ef_triggered)
            || ((f & ef_empty) && refcount_.load(std::memory_order_relaxed) == 1);
    }

    // This event has no listeners.
    bool idle() const noexcept {
        return (relaxed_flags() & ef_empty) != 0;
    }

    // The event has triggered. The acquire load orders the caller after the
    // triggering thread, so the caller can read what that thread wrote
    // before it triggered.
    bool triggered() const noexcept {
        return (flags_.load(std::memory_order_acquire) & ef_triggered) != 0;
    }

    inline uint32_t lock() {
        while (true) {
            uint32_t flags = relaxed_flags();
            if ((flags & ef_lock) == 0
                && flags_.compare_exchange_weak(flags, flags | ef_lock, std::memory_order_acquire, std::memory_order_relaxed)) {
                return flags;
            }
            spinlock_hint();
        }
    }

    inline uint32_t untriggered_lock() {
        while (true) {
            // acquire for the same reason as `triggered()`
            uint32_t flags = flags_.load(std::memory_order_acquire);
            if ((flags & ef_triggered)
                || ((flags & ef_lock) == 0
                    && flags_.compare_exchange_weak(flags, flags | ef_lock, std::memory_order_acquire, std::memory_order_relaxed))) {
                return flags;
            }
            spinlock_hint();
        }
    }

    inline void unlock(uint32_t flags) {
        flags_.store(flags, std::memory_order_release);
    }

    inline void add_listener_unlock(std::coroutine_handle<> coroutine, uint32_t flags) {
        add_listener_unlock(reinterpret_cast<uintptr_t>(coroutine.address()), flags);
    }

    inline void add_listener_unlock(quorum_event_body* qb, uint32_t flags) {
        add_listener_unlock(reinterpret_cast<uintptr_t>(qb) | lf_quorum, flags);
    }

    inline void remove_listener(std::coroutine_handle<> coroutine) {
        remove_listener_unlock(reinterpret_cast<uintptr_t>(coroutine.address()), lock());
    }

    inline void remove_listener_unlock(quorum_event_body* qb, uint32_t flags) {
        remove_listener_unlock(reinterpret_cast<uintptr_t>(qb) | lf_quorum, flags);
    }

    inline bool trigger() {
        auto f = untriggered_lock();
        return !(f & ef_triggered) && trigger_unlock(f);
    }

    inline std::coroutine_handle<> driver_trigger(driver* drv);

    inline bool trigger_unlock(uint32_t flags, driver* drv = nullptr,
                               std::coroutine_handle<>* coh = nullptr);


    std::atomic<uint32_t> refcount_ = 1;
    std::atomic<uint32_t> flags_ = ef_empty;
    small_vector<uintptr_t, 3> listeners_;

private:
    void add_listener_unlock(uintptr_t listener, uint32_t flags) {
        // A listener is either a `coroutine_handle<T>::address()` or the
        // address of a `quorum_event_body`. Quorum bodies are distinguished by
        // setting the `lf_quorum` bit, bit 0; this is safe because coroutines
        // and quorum bodies are both aligned.
        assert(listener && (flags & ef_triggered) == 0);
        listeners_.push_back(listener);
        unlock(flags & ~ef_empty);
    }

    void remove_listener_unlock(uintptr_t listener, uint32_t flags) {
        // Remove a listener. It might have been added multiple times;
        // `remove_listener_unlock` will be called the same number of times.
        for (auto& l : listeners_) {
            if (l == listener) {
                l = listeners_.back();
                listeners_.pop_back();
                break;
            }
        }
        unlock(flags | (listeners_.empty() ? ef_empty : 0));
    }

    static std::coroutine_handle<task_promise_base> listener_coroutine(uintptr_t l) noexcept {
        return std::coroutine_handle<task_promise_base>::from_address(reinterpret_cast<void*>(l));
    }

    static quorum_event_body* listener_quorum(uintptr_t l) noexcept {
        return reinterpret_cast<quorum_event_body*>(l & ~lf_quorum);
    }
};


// quorum_event_body
//    A subclass of event_body. Implements `any()` and `all()` by tracking
//    member events, counting the number that have triggered, and triggering its
//    own event (the event_body base type) once a quorum is reached.
//
//    The `ef_interest` and `ef_want_interest` flags implement an optimization
//    that avoids allocating separate memory for `interest{}`.

struct quorum_event_body : event_body {
    static constexpr uint32_t ef_initial = ef_quorum | ef_empty | ef_empty_members;

    quorum_event_body(size_t quorum)
        : event_body(ef_initial | ef_lock), quorum_(quorum) {
    }

    template<typename... Es>
    static quorum_event_body* make(size_t quorum, Es&&... es) {
        quorum_event_body* qeb = new quorum_event_body(quorum);
        uint32_t qf = ef_initial;
        ((qf = qeb->add_member(qf, std::forward<Es>(es))), ...);
        qeb->seal(qf);
        return qeb;
    }

    uint32_t add_member(uint32_t qf, event_handle eh) {
        uint32_t ef;
        if (!eh || ((ef = eh->untriggered_lock()) & ef_triggered)) {
            ++triggered_;
            return qf;
        }
        eh->add_listener_unlock(this, ef);
        if (ef & ef_want_interest) {
            qf |= ef_want_interest;
        }
        members_.push_back(std::move(eh));
        return qf & ~ef_empty_members;
    }

    template <typename E>
    inline uint32_t add_member(uint32_t qf, E&& e) {
        return add_member(qf, make_event(std::forward<E>(e)).handle());
    }

    inline uint32_t add_member(uint32_t qf, interest) {
        return (qf | ef_want_interest) + ef_interest;
    }

    inline void seal(uint32_t qf) {
        if (triggered_ >= quorum_) {
            trigger_unlock(qf);
        } else {
            unlock(qf);
        }
    }

    // Called by a member event when it triggers. Removes that event from
    // members_ (once), increases the triggered_ count, and potentially triggers
    // this event.
    void trigger_member(event_body* e, driver* drv, std::coroutine_handle<>* coh) {
        auto qf = lock();
        for (auto& mem : members_) {
            if (mem.get() == e) {
                ++triggered_;
                mem.swap(members_.back());
                members_.pop_back();
                if (members_.empty()) {
                    qf |= ef_empty_members;
                }
                break;
            }
        }
        if (!(qf & ef_triggered) && triggered_ >= quorum_) {
            trigger_unlock(qf, drv, coh);
        } else if ((qf & ef_empty_members)
                   && refcount_.load(std::memory_order_relaxed) == 0) {
            delete this;
        } else {
            unlock(qf);
        }
    }

    inline void fix_want_interest(event_handle& ievent);

    uint32_t cull_members(uint32_t qf) {
        for (auto it = members_.begin(); it != members_.end(); ) {
            auto f = (*it)->untriggered_lock();
            if (f & ef_triggered) {
                // The triggered event `*it` is still in our members list. This
                // only happens when the event is still triggering & hasn't yet
                // gotten around to removing itself from our members list. We
                // must wait for them to remove themselves.
                ++it;
            } else {
                (*it)->remove_listener_unlock(this, f);
                it->swap(members_.back());
                members_.pop_back();
            }
        }
        return members_.empty() ? qf | ef_empty_members : qf;
    }

    // Drop a reference from `event_handle`.
    //
    // A quorum_event_body is kept alive by handle references, counted in
    // `refcount_`, and member references, listed in `members_` and protected by
    // `lock_`. Members remove themselves when triggered (by calling
    // `trigger_member`) or are culled after trigger (when the last handle
    // reference is dropped). The link between `members_` and reference counts
    // means that the lock must be held while decrementing `refcount_` from 1 to
    // 0; otherwise there could be a race between `trigger_member` deleting the
    // body and this function deleting the body.
    void hard_deref() {
        auto f = lock();
        if (refcount_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            unlock(f);      // other handles remain
            return;
        }
        if (!(f & ef_triggered)) {
            f = cull_members(f);
        }
        if (f & ef_empty_members) {
            delete this;
        } else {
            unlock(f);      // a triggering member's `trigger_member` deletes us
        }
    }


    small_vector<event_handle, 3> members_;
    uint32_t triggered_ = 0;
    uint32_t quorum_;
};

// event_body::trigger_unlock: the key trigger machinery

inline bool event_body::trigger_unlock(uint32_t f, driver* drv,
                                       std::coroutine_handle<>* coh) {
    bool result = !(f & ef_empty)
        || refcount_.load(std::memory_order_acquire) > 1;
    // Triggering a quorum removes it from its members' listener lists, but that
    // might cause recursive triggers and eventually drop the last remaining
    // reference to `this`. Add a temporary reference so the quorum survives
    // until the end.
    if (f & ef_quorum) {
        ref();
        auto qbody = static_cast<quorum_event_body*>(this);
        f = qbody->cull_members(f);
    }
    // Process listeners: remove quorums, maybe claim 1 `drv` coroutine,
    // and collect the drivers of the coroutines that remain.
    small_vector<uintptr_t, 3> quorums;
    small_vector<driver*, 3> drivers;
    auto lit = listeners_.begin(), oit = lit, eit = listeners_.end();
    for (; lit != eit; ++lit) {
        if (*lit & lf_quorum) {
            quorums.push_back(*lit);
            continue;
        }
        auto lcoh = listener_coroutine(*lit);
        driver* ldrv = lcoh.promise().home_;
        // When called via `driver_trigger`, return the first coroutine for
        // that driver for immediate execution. (A coroutine from an earlier
        // incarnation of `drv` belongs to a thread that has exited and never
        // runs again; it stays listed until `driver_trigger` drops it.)
        if (ldrv == drv
            && !*coh
            && lcoh.promise().home_incarnation_ == drv->incarnation_) {
            *coh = lcoh;
            continue;
        }
        // Otherwise `lcoh` stays listed, and its driver must come back for
        // it. `drv` does that by itself for the event it is triggering, but
        // a quorum may be triggered by one of its members, so it is posted to
        // `drv` like any other driver.
        if ((ldrv != drv || (f & ef_quorum))
            && std::find(drivers.begin(), drivers.end(), ldrv) == drivers.end()) {
            drivers.push_back(ldrv);
        }
        if (oit != lit) {
            *oit = *lit;
        }
        ++oit;
    }
    listeners_.truncate(oit);
    // Unlock before triggering quorums to avoid deadlock with quorum
    // trigger_member (which acquires our lock).
    unlock(f | ef_triggered | (listeners_.empty() ? ef_empty : 0));
    // Inform quorums. This comes before the posts below: a driver that
    // receives this event can rely on having already received any quorums
    // that this trigger completed (`driver::keepalive()` depends on it).
    for (auto listener : quorums) {
        auto qb = listener_quorum(listener);
        qb->trigger_member(this, drv, coh);
    }
    if (!drivers.empty()) {
        // Post this event to each driver that has coroutines left to run.
        // Different drivers use `migrate_`; this driver uses `asap_` or
        // `triggering_`.
        ref(drivers.size());
        bool nondrv = !drv;
        if (!drv) {
            drv = driver::current.get();
        }
        for (auto* d : drivers) {
            if (d != drv) {
                d->migrate_asap(event_handle{this});
            } else if (nondrv) {
                d->asap_.emplace_back(this);
            } else {
                d->triggering_.emplace_back(this);
            }
        }
    }
    if (f & ef_quorum) {
        event_handle{this}; // release temporary reference
    }
    return result;
}

inline std::coroutine_handle<> event_body::driver_trigger(driver* drv) {
    std::coroutine_handle<> coh(nullptr);
    if ((flags_.load(std::memory_order_relaxed) & (ef_empty | ef_triggered)) == (ef_empty | ef_triggered)) {
        // definitely nothing left to do, don't bother locking
        return coh;
    }
    auto f = lock();
    if (!(f & ef_triggered)) {
        trigger_unlock(f, drv, &coh);
        return coh;
    }
    // Otherwise, already triggered, but a coroutine for this driver may
    // remain.
    for (auto it = listeners_.begin(); it != listeners_.end(); ) {
        auto& promise = listener_coroutine(*it).promise();
        if (promise.home_ != drv) {
            ++it;
            continue;
        }
        // (a coroutine from an earlier incarnation is dropped, not run)
        bool live = promise.home_incarnation_ == drv->incarnation_;
        if (live) {
            coh = listener_coroutine(*it);
        }
        *it = listeners_.back();
        listeners_.pop_back();
        if (live) {
            break;
        }
    }
    unlock(f | (listeners_.empty() ? ef_empty : 0));
    return coh;
}


// event_handle implementation
//    Reference-counted smart pointer for event_body

inline event_handle::event_handle(event_body* eb) noexcept
    : eb_(eb) {
}

inline event_handle::event_handle(const event_handle& x) noexcept
    : eb_(x.eb_) {
    if (eb_) {
        eb_->ref();
    }
}

inline event_handle::event_handle(event_handle&& x) noexcept
    : eb_(std::exchange(x.eb_, nullptr)) {
}

inline event_handle& event_handle::operator=(std::nullptr_t) {
    event_handle tmp;
    std::swap(eb_, tmp.eb_);
    return *this;
}

inline event_handle& event_handle::operator=(const event_handle& x) {
    if (this != &x) {
        event_handle tmp(x);
        std::swap(eb_, tmp.eb_);
    }
    return *this;
}

inline event_handle& event_handle::operator=(event_handle&& x) noexcept {
    if (this != &x) {
        event_handle tmp(std::move(x));
        std::swap(eb_, tmp.eb_);
    }
    return *this;
}

inline event_handle::~event_handle() {
    if (!eb_) {
        return;
    }
    // `ef_quorum` never changes, so a relaxed read is enough
    if (!(eb_->relaxed_flags() & ef_quorum)) {
        if (eb_->refcount_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete eb_;
        }
        return;
    }
    // quorum: exit early, without locking, if a reference still exists
    auto ref = eb_->refcount_.load(std::memory_order_acquire);
    if (ref > 1 && eb_->refcount_.compare_exchange_weak(ref, ref - 1, std::memory_order_acq_rel)) {
        return;
    }
    static_cast<quorum_event_body*>(eb_)->hard_deref();
}

inline void event_handle::swap(event_handle& x) noexcept {
    auto tmp = eb_;
    eb_ = x.eb_;
    x.eb_ = tmp;
}

inline bool event_handle::triggered() const noexcept {
    return !eb_ || eb_->triggered();
}

inline bool event_handle::empty() const noexcept {
    return !eb_ || eb_->empty();
}

inline bool event_handle::idle() const noexcept {
    return !eb_ || eb_->idle();
}



// task_event_awaiter
//    Awaiter for `co_await event` inside a task.

struct task_event_awaiter {
    event_handle eh_;
    std::coroutine_handle<task_promise_base> coroutine_;

    ~task_event_awaiter() {
        if (coroutine_) {
            eh_->remove_listener(coroutine_);
        }
    }
    bool await_ready() noexcept {
        return eh_.triggered();
    }
    template <typename T>
    bool await_suspend(std::coroutine_handle<task_promise<T>> awaiting) noexcept {
        event_body* eb = eh_.get();
        // apply interest{} if necessary, which might trigger `eb`
        if (eb->relaxed_flags() & ef_want_interest) {
            static_cast<quorum_event_body*>(eb)->fix_want_interest(awaiting.promise().make_interest());
        }
        uint32_t ef = eb->untriggered_lock();
        if (ef & ef_triggered) {
            return false;
        }
        coroutine_ = task_promise_base::convert_handle(awaiting);
        coroutine_.promise().set_loop_session();
        eb->add_listener_unlock(coroutine_, ef);
        return true;
    }
    void await_resume() {
        // Check if our driver is being cleared, or has been cleared since we
        // suspended. Either can only happen if we suspended
        // ((bool) coroutine_).
        bool clearing = coroutine_ && !coroutine_.promise().check_loop_session();
        // Optimization: Don't call remove_listener, which will do nothing
        coroutine_ = nullptr;
        // Recover memory when clearing a driver (for instance, if a test exits
        // early). driver::clear() triggers all outstanding events and unblocks
        // their waiting coroutines, but those might have other coroutines
        // waiting for their results. We destroy the whole chain by forcing the
        // event-unblocked coroutines to throw an exception; that exception is
        // propagated through their awaiters.
        if (clearing) {
            throw clearing_exception{};
        }
    }
};

inline task_event_awaiter task_promise_base::await_transform(event ev) {
    return task_event_awaiter{std::move(ev).handle(), nullptr};
}


// Support `interest{}` and `interest_event{}`

inline event_handle& task_promise_base::make_interest() {
    if (!has_interest_) {
        interest_ = event_handle(new event_body);
        has_interest_ = true;
    }
    return interest_;
}

inline task_event_awaiter task_promise_base::await_transform(interest) {
    return task_event_awaiter{make_interest(), nullptr};
}

// make_event(interest)
//    Wrap bare `interest{}` in a single-member quorum. This is used when
//    `interest{}` appears as the sole argument to any()/all().

inline event make_event(interest) {
    auto q = detail::quorum_event_body::make(1, interest{});
    return event_handle(q);
}

// interest_event_awaiter: for `co_await interest_event{}`

struct interest_event_awaiter {
    event_handle handle_;
    bool await_ready() noexcept { return true; }
    void await_suspend(std::coroutine_handle<>) noexcept { }
    event await_resume() { return event(std::move(handle_)); }
};

inline interest_event_awaiter task_promise_base::await_transform(interest_event) {
    return interest_event_awaiter{make_interest()};
}

// fix_want_interest(ievent)
//    Called when this quorum and/or its transitive members need to apply
//    interest{}. The `ievent` is the lazily-created event_handle representing
//    interest; it may have already triggered.

inline void quorum_event_body::fix_want_interest(event_handle& ievent) {
    uint32_t qf = lock();
    qf &= ~ef_want_interest;
    if (qf & ef_triggered) {
        unlock(qf);
        return;
    }
    // Apply local interest (this quorum has one or more `interest{}` members)
    while (qf >= ef_interest) {
        qf = add_member(qf - ef_interest, ievent);
    }
    // That might trigger `this`. If it does, exit now, *without* propagating
    // interest{} to members. They will need to be awaited explicitly to get
    // the interest notification.
    if (triggered_ >= quorum_) {
        trigger_unlock(qf);
        return;
    }
    // Update members who want interest. Just as with `trigger_unlock()`, we
    // cannot call `mem.fix_want_interest()` directly, since those calls might
    // eventually delete `this`.
    small_vector<event_handle, 3> wi_members;
    for (auto& mem : members_) {
        if (mem->relaxed_flags() & ef_want_interest) {
            wi_members.push_back(mem);
        }
    }
    unlock(qf);
    for (auto& mem : wi_members) {
        static_cast<quorum_event_body*>(mem.get())->fix_want_interest(ievent);
    }
}


// task_mutex_guard_awaiter<shared>
//    Awaiter for `co_await` on a lock guard, as in `co_await mutex.lock()`.
//    Holds the guard while the coroutine waits and returns it on resumption.

template <bool shared>
struct task_mutex_guard_awaiter : public task_event_awaiter {
    using parent = task_event_awaiter;
    mutex_guard<shared> guard_;

    mutex_guard<shared> await_resume() {
        parent::await_resume();
        return std::move(guard_);
    }
};


// task_promise_base methods

inline event task_promise_base::resolution() {
    if (!resolution_ && !resolving_) {
        resolution_ = event_handle(new event_body);
    }
    return event(resolution_);
}

// prepare_awaiter - when coroutine `awaiter` calls `co_await awaitee`, we
// call `awaitee.promise().prepare_awaiter(awaiter.promise())`

inline std::coroutine_handle<> task_promise_base::prepare_awaiter(task_promise_base& awaiter) {
    // check task compatibility: same driver, same incarnation, awaitee not
    // detached
    if (home_ != awaiter.home_ || home_incarnation_ != awaiter.home_incarnation_) {
        fatal(cotamer_errc::cross_driver_await);
    } else if (detached_) {
        fatal(cotamer_errc::empty_await);
    }
    // awaiter is interested in awaitee
    if (interest_) {
        interest_->trigger();
    } else {
        has_interest_ = true;
    }
    // record awaiter in awaitee’s promise
    awaiter_ = reinterpret_cast<uintptr_t>(&awaiter);
    awaiter.awaiting_ = this;
    // mark resolution point forwarding
    if (forwarded_) {
        forwarded_ = false;
        awaiter.forward_ = this;
    }
    // Awaitee can be resolving only if awaitee is blocked at a resolution
    // point, but awaitee was subject to cotamer::forward().
    if (resolving_) {
        // assert(awaiter.forward_); - this assertion holds
        if (active_awaiter()) {
            // Awaitee is being actively awaited → clear resolution point and
            // execute it
            resolving_ = false;
            resolution_ = nullptr;
            return base_handle();
        }
        // Awaitee is not actively awaited → forward resolution point
        // (for exposure via resolution())
        awaiter.resolution_point();
    }
    return std::noop_coroutine();
}

// clear_awaiter - undo `prepare_awaiter` when the awaiting coroutine resumes
// or the awaitee is destroyed

inline void task_promise_base::clear_awaiter() {
    auto aw = awaiter();
    if (!aw) {
        return;
    }
    awaiter_ = 0;
    aw->awaiting_ = nullptr;
    if (aw->forward_) {
        aw->forward_ = nullptr;
        aw->resolving_ = false;
        aw->resolution_ = nullptr;
    }
}

inline void task_promise_base::resolution_point() {
    resolving_ = true;
    if (resolution_) {
        resolution_->trigger();
    }
    if (auto aw = awaiter()) {
        if (aw->forward_) {
            aw->resolution_point();
        }
    } else if (auto eh = awaiter_event()) {
        eh->trigger();
    }
}

template <typename T>
inline std::coroutine_handle<> task_final_awaiter::await_suspend(std::coroutine_handle<task_promise<T>> self) noexcept {
    auto& p = self.promise();
    // trigger resolution event, since the task is done
    p.resolution_point();
    // resume awaiter directly, unless resolve() is driving the chain
    auto aw = p.awaiter();
    if (aw && !p.in_resolve_) {
        return aw->base_handle();
    }
    // destroy if detached and then return to event loop
    if (p.detached_) {
        self.destroy();
    }
    return std::noop_coroutine();
}

}


// event methods

inline event::event()
    : ep_(new detail::event_body) {
}

inline event::event(detail::event_handle ev)
    : ep_(std::move(ev)) {
}

inline event::event(std::nullptr_t) {
}

inline bool event::triggered() const noexcept {
    return ep_.triggered();
}

inline bool event::empty() const noexcept {
    return ep_.empty();
}

inline bool event::idle() const noexcept {
    return ep_.idle();
}

inline int event::user_flags() const noexcept {
    return ep_ ? (ep_->relaxed_flags() & detail::efm_user) >> detail::efs_user : 0;
}

inline void event::set_user_flags(int flags) {
    if (!ep_
        || (ep_->relaxed_flags() & detail::efm_kind) != detail::efk_user
        || (flags & ~(detail::efm_user >> detail::efs_user))) {
        throw std::system_error(std::make_error_code(std::errc::operation_not_permitted));
    }
    ep_->set_flags(detail::efk_user, flags << detail::efs_user);
}

inline bool event::trigger() {
    return ep_ && ep_->trigger();
}

inline event& event::arm() {
    if (ep_.triggered()) {
        std::exchange(ep_, detail::event_handle{new detail::event_body});
    }
    return *this;
}

inline bool event::operator==(const event& x) const noexcept {
    return ep_.get() == x.ep_.get();
}

inline bool event::operator!=(const event& x) const noexcept {
    return ep_.get() != x.ep_.get();
}

inline const detail::event_handle& event::handle() const& noexcept {
    return ep_;
}

inline detail::event_handle&& event::handle() && noexcept {
    return std::move(ep_);
}


// task methods

namespace detail {
inline task<> make_task(event e) {
    co_await e;
}
}

template <typename T>
inline task<T>::task(handle_type handle) noexcept
    : handle_(handle) {
}

template <typename T>
inline task<T>::task(event e) noexcept requires std::is_void_v<T>
    : task(detail::make_task(std::move(e))) {
}

template <typename T>
inline task<T>::task(task&& x) noexcept
    : handle_(std::exchange(x.handle_, nullptr)) {
}

template <typename T>
inline task<T>& task<T>::operator=(task&& x) noexcept {
    if (this != &x) {
        if (handle_) {
            handle_.destroy();
        }
        handle_ = std::exchange(x.handle_, nullptr);
    }
    return *this;
}

template <typename T>
inline task<T>::~task() {
    if (handle_) {
        handle_.destroy();
    }
}

template <typename T>
inline task<T>::operator bool() const noexcept {
    return !!handle_;
}

template <typename T>
inline bool task<T>::empty() const noexcept {
    return !handle_;
}

template <typename T>
inline bool task<T>::done() const {
    return handle_ && handle_.done();
}

template <typename T>
inline bool task<T>::resolvable() const {
    return handle_ && handle_.promise().resolving_;
}

template <typename T>
inline bool task<T>::resolve() {
    if (handle_ && handle_.promise().resolving_) {
        return handle_.promise().resolve();
    }
    return handle_ && handle_.done();
}

template <typename T>
inline event task<T>::resolution() {
    return handle_ ? handle_.promise().resolution() : event();
}

template <typename T>
inline void task<T>::start() {
    if (!handle_ || handle_.done()) {
        return;
    }
    auto& p = handle_.promise();
    if (p.interest_) {
        p.interest_->trigger();
    } else {
        p.has_interest_ = true;
    }
}

template <typename T>
inline void task<T>::detach() {
    if (handle_) {
        handle_.promise().detach();
        handle_ = nullptr;
    }
}

template <typename T>
inline void task<T>::destroy() {
    if (handle_) {
        handle_.destroy();
    }
    handle_ = nullptr;
}

template <typename T>
inline detail::task_awaiter<T> task<T>::operator co_await() const noexcept {
    if (!handle_) {
        detail::fatal(cotamer_errc::empty_await);
    }
    return detail::task_awaiter<T>{handle_};
}

template <typename T>
inline auto task<T>::promise_ptr() const noexcept -> const promise_type* {
    return handle_ ? &handle_.promise() : nullptr;
}

template <typename T>
inline auto task<T>::promise_ptr() noexcept -> promise_type* {
    return handle_ ? &handle_.promise() : nullptr;
}


// driver methods

inline clock driver::clock() const noexcept {
    return real_time_ ? cotamer::clock::real_time : cotamer::clock::virtual_time;
}

inline void driver::set_clock(cotamer::clock ct) {
    real_time_ = (ct == cotamer::clock::real_time);
}

inline system_time_point driver::now() noexcept {
    if (real_time_) {
        return std::chrono::system_clock::now();
    }
    // virtual time starts at 2021-10-12 20:21:09 UTC
    constexpr system_time_point virtual_epoch{std::chrono::seconds{1634070069}};
    return virtual_epoch + std::chrono::duration_cast<std::chrono::system_clock::duration>(snow_.time_since_epoch());
}

inline steady_time_point driver::steady_now() noexcept {
    if (real_time_) {
        return std::chrono::steady_clock::now();
    }
    return snow_;
}

inline void driver::step_time() noexcept {
    if (!real_time_) {
        snow_ += duration{1};
    }
}

inline bool driver::empty() const noexcept {
    return asap_.empty()
        && timed_.empty()
        && nfdctl_ == 0
        && !fds_.has_update()
        && !lock_.load(std::memory_order_relaxed)
        && guard_count_ == 0
        && !signal_waiting_;
}

inline driver::current_ptr::current_ptr()
    : drv_(driver::acquire()) {
}

inline driver::current_ptr::~current_ptr() {
    drv_->retire();
    // Thread-local destructors that run later must see no driver. The store
    // is volatile because this object’s lifetime is ending, so a compiler
    // may drop an ordinary store.
    static_cast<driver* volatile&>(drv_) = nullptr;
}

inline bool driver::clearing() const noexcept {
    return loop_session_ & 1;
}

inline unsigned driver::loop_session() const noexcept {
    return loop_session_;
}

inline void driver::asap(event e) {
    if (e.handle()) {
        asap_.emplace_back(std::move(e).handle());
    }
}

inline event driver::asap() {
    event e;
    asap(e);
    return e;
}

// driver::at, driver::after
//    Timers never trigger immediately, even if the deadline has already
//    passed; the driver loop triggers them. So `co_await after(0ms)` yields
//    to other tasks in both real and virtual time.

inline void driver::at(steady_time_point t, event e) {
    if (e.handle()) {
        timed_.emplace(t, std::move(e).handle());
    }
}

inline event driver::at(steady_time_point t) {
    event e;
    at(t, e);
    return e;
}

inline void driver::at(system_time_point t, event e) {
    after(t - now(), std::move(e));
}

inline event driver::at(system_time_point t) {
    return after(t - now());
}

inline void driver::after(duration d, event e) {
    at(steady_now() + d, std::move(e));
}

inline event driver::after(duration d) {
    return at(steady_now() + d);
}

template <typename Rep, typename Period>
inline event driver::after(const std::chrono::duration<Rep, Period>& d) {
    return at(steady_now() + std::chrono::duration_cast<duration>(d));
}

template <typename Rep, typename Period>
inline void driver::after(const std::chrono::duration<Rep, Period>& d, event e) {
    at(steady_now() + std::chrono::duration_cast<duration>(d), std::move(e));
}

inline event driver::file_event(const cotamer::fd& f, fdevent mask) {
    return fds_.watch(f.fileno(), mask, f.body(), this);
}

inline void driver::loop() {
    loop(looptype::complete);
}

inline bool driver::poll() {
    return loop(looptype::poll);
}


// driver_guard
//    A guard counts toward `guard_count_` only within the loop session in
//    which it was created, and is released only on its driver’s thread.
//    Elsewhere (for instance, when a thread destroys a coroutine left by a
//    thread that has exited) releasing it does nothing.

inline driver_guard::driver_guard() {
    auto drv = driver::current.get();
    if (drv && !drv->clearing()) {
        drv_ = drv;
        loop_session_ = drv->loop_session();
        ++drv->guard_count_;
    } else {
        drv_ = nullptr;
    }
}

inline void driver_guard::release() {
    if (drv_
        && drv_ == driver::current.get()
        && drv_->loop_session() == loop_session_) {
        --drv_->guard_count_;
    }
}

inline driver_guard::~driver_guard() {
    release();
}

inline driver_guard::driver_guard(driver_guard&& x)
    : drv_(std::exchange(x.drv_, nullptr)),
      loop_session_(x.loop_session_) {
}

inline driver_guard& driver_guard::operator=(driver_guard&& x) {
    if (this != &x) {
        release();
        drv_ = std::exchange(x.drv_, nullptr);
        loop_session_ = x.loop_session_;
    }
    return *this;
}


// free functions

inline void set_clock(cotamer::clock ct) {
    bool is_real = ct == cotamer::clock::real_time;
    driver::global_real_time = is_real;
    driver::current->set_clock(ct);
}

inline system_time_point now() noexcept {
    return driver::current->now();
}

inline steady_time_point steady_now() noexcept {
    return driver::current->steady_now();
}

inline void step_time() noexcept {
    driver::current->step_time();
}

inline void keepalive(event e) {
    driver::current->keepalive(std::move(e));
}

inline event asap() {
    return driver::current->asap();
}

inline event at(steady_time_point t) {
    return driver::current->at(t);
}

inline event at(system_time_point t) {
    return driver::current->at(t);
}

inline event at_signal(int signo) {
    return driver::current->at_signal(signo);
}

inline event at_signal_weak(int signo) {
    return driver::current->at_signal_weak(signo);
}

inline event after(duration d) {
    return driver::current->after(d);
}

template <typename Rep, typename Period>
inline event after(const std::chrono::duration<Rep, Period>& d) {
    return driver::current->after(d);
}

inline event file_event(const fd& f, fdevent mask) {
    return driver::current->file_event(f, mask);
}

inline event readable(const fd& f) {
    return driver::current->file_event(f, fdevent::read);
}

inline event writable(const fd& f) {
    return driver::current->file_event(f, fdevent::write);
}

inline event closed(const fd& f) {
    return driver::current->file_event(f, fdevent::close);
}


// Event combinators

// any(), all()
//    Multi-argument forms create a quorum_event_body. Single-argument forms
//    pass through to make_event (no quorum needed). Zero-argument forms
//    return an appropriate event.

template <typename... Es>
inline event any(Es&&... es) {
    auto q = detail::quorum_event_body::make(1, std::forward<Es>(es)...);
    return detail::event_handle(q);
}

template <typename E>
inline event any(E&& e) {
    return detail::make_event(std::forward<E>(e));
}

inline event any() {
    // An untriggered event (false is the identity for logical or)
    return event();
}


template <typename... Es>
inline event all(Es&&... es) {
    auto q = detail::quorum_event_body::make(sizeof...(Es), std::forward<Es>(es)...);
    return detail::event_handle(q);
}

template <typename E>
inline event all(E&& e) {
    return detail::make_event(std::forward<E>(e));
}

inline event all() {
    // A triggered event (true is the identity for logical and)
    return event(nullptr);
}


// combinator helpers

namespace detail {
namespace races {

template <typename T> struct param {
    using type = event;
    using return_type = void;
    using alternative_type = std::monostate;

    template <typename E>
    static event make(E&& e) {
        return make_event(std::forward<E>(e));
    }
    static void resolve(event&) {
    }
    static std::monostate resolve_alternative(event&) {
        return std::monostate{};
    }
};
template <typename T> struct param<task<T>> {
    using type = task<T>;
    using return_type = T;
    using alternative_type = task_alternative_type_t<task<T>>;

    static task<T> make(task<T>&& t) {
        t.start();
        return std::move(t);
    }
    static return_type resolve(task<T>& t) {
        return t.promise_ptr()->result();
    }
    static alternative_type resolve_alternative(task<T>& t) {
        if constexpr (std::is_void_v<return_type>) {
            t.promise_ptr()->result();
            return std::monostate{};
        } else {
            return t.promise_ptr()->result();
        }
    }
};
template <typename T> struct param<task<T>&> : param<task<T>> {
    using type = task<T>&;

    static task<T>& make(task<T>& t) {
        t.start();
        return t;
    }
};
template <typename T> struct param<task<T>&&> : param<task<T>> { };


struct make_quorum_s {
    template <typename... Ts>
    event operator()(Ts&... ts) {
        quorum_event_body* qeb = new quorum_event_body(1);
        uint32_t qf = quorum_event_body::ef_initial;
        ((add(qeb, qf, ts)), ...);
        qeb->seal(qf);
        return event_handle(qeb);
    }
    template <typename T>
    void add(quorum_event_body* qeb, uint32_t& qf, T& t) {
        if constexpr (is_task_v<T>) {
            if (auto p = t.promise_ptr()) {
                p->awaiter_ = reinterpret_cast<uintptr_t>(qeb) | 1;
            }
        } else {
            qf = qeb->add_member(qf, t);
        }
    }
};

struct find_resolved_s {
    template <typename... Ts>
    size_t operator()(Ts&... ts) {
        size_t n = 0;
        ((is_resolved(ts) || (++n, false)) || ...);
        return n;
    }
    template <typename T>
    bool is_resolved(T& t) {
        if constexpr (is_task_v<T>) {
            return t.resolve();
        } else {
            return t.triggered();
        }
    }
};

struct select_value_s {
    size_t index;

    template <typename... Ts>
    auto operator()(Ts&... ts) -> common_task_value_type_t<Ts...> {
        using V = common_task_value_type_t<Ts...>;
        return select<V>(0, ts...);
    }
    template <typename V, typename T>
    V select(size_t, T& t) {
        return races::param<T>::resolve(t);
    }
    template <typename V, typename T, typename... Ts>
    V select(size_t i, T& t, Ts&... ts) {
        return i == index ? races::param<T>::resolve(t) : select<V>(i + 1, ts...);
    }
};

template <typename Variant>
struct select_variant_s {
    size_t index;

    template <typename... Ts>
    Variant operator()(Ts&... ts) {
        return select<0>(ts...);
    }
    template <size_t I, typename T>
    Variant select(T& t) {
        return Variant{std::in_place_index<I>, races::param<T>::resolve_alternative(t)};
    }
    template <size_t I, typename T, typename... Ts>
    Variant select(T& t, Ts&... ts) {
        if (I == index) {
            return Variant{std::in_place_index<I>, races::param<T>::resolve_alternative(t)};
        }
        return select<I + 1>(ts...);
    }
};

struct clear_awaiter_s {
    template <typename... Ts>
    void operator()(Ts&... ts) {
        ((clear(ts)), ...);
    }
    template <typename T>
    void clear(T& t) {
        if constexpr (is_task_v<T>) {
            if (auto p = t.promise_ptr()) {
                p->awaiter_ = 0;
            }
        }
    }
};

}

template <typename... Ts>
struct race_params {
    using first_type = typename std::tuple_element<0, std::tuple<Ts...>>::type;
    std::tuple<Ts...> args;
    bool awaited = false;

    template <typename... Us>
    race_params(Us&&... us)
        : args(races::param<Us&&>::make(std::forward<Us>(us))...) {
    }
    ~race_params() {
        if (awaited) {
            std::apply(races::clear_awaiter_s{}, args);
        }
    }
    size_t find_resolved() {
        return std::apply(races::find_resolved_s{}, args);
    }
    task_alternative_type_t<first_type> select_first() {
        return races::param<first_type>::resolve_alternative(std::get<0>(args));
    }
    auto select_value(size_t index) requires requires { typename common_task_value_type<Ts...>::type; } {
        return std::apply(races::select_value_s{index}, args);
    }
    std::variant<task_alternative_type_t<Ts>...> select_variant(size_t index) {
        using Variant = std::variant<task_alternative_type_t<Ts>...>;
        return std::apply(races::select_variant_s<Variant>{index}, args);
    }
    event make_event() {
        awaited = true;
        return std::apply(races::make_quorum_s{}, args);
    }
    void after_event() {
        std::apply(races::clear_awaiter_s{}, args);
        awaited = false;
    }
};

template <typename... Ts>
using race_params_t = race_params<typename races::param<Ts>::type...>;

}

// attempt(t, e...)
//    Runs a version of `t` with cancellation support via the `e` arguments.
//    The returned task, `task<std::optional<T>>`, resolves to `t`’s return
//    value, unless one of the `e` arguments triggers first, in which case it
//    resolves to `std::nullopt`.

template <typename T, typename... Es>
task<std::optional<task_attempt_type_t<T>>> attempt(T&& t, Es&&... es) {
    detail::race_params_t<T, Es...> ax(std::forward<T>(t), std::forward<Es>(es)...);
    while (true) {
        co_await resolve{};
        size_t ridx = ax.find_resolved();
        if (ridx == 0) {
            co_return ax.select_first();
        } else if (ridx != 1 + sizeof...(es)) {
            co_return std::nullopt;
        }
        co_await ax.make_event();
        ax.after_event();
    }
}

// attempt(lock, e...)
//    Waits for a mutex until one of the `e` arguments triggers. The returned
//    guard owns the mutex if it was acquired first; otherwise the guard has
//    given up its place in line. The guard is held by value in the coroutine,
//    so destroying the task gives up the request or the lock.

namespace detail {
template <bool shared, typename... Es>
task<mutex_guard<shared>> attempt_lock(mutex_guard<shared> guard, Es&&... es) {
    event request = guard.lock_request(false);
    if (!request.triggered()) {
        co_await any(std::move(request), std::forward<Es>(es)...);
    }
    guard.abandon();
    co_return std::move(guard);
}
}

template <bool shared, typename... Es>
inline task<mutex_guard<shared>> attempt(mutex_guard<shared>&& guard, Es&&... es) {
    return detail::attempt_lock(std::move(guard), std::forward<Es>(es)...);
}

template <typename... Es>
inline task<unique_lock> attempt(mutex& m, Es&&... es) {
    return detail::attempt_lock(m.lock(), std::forward<Es>(es)...);
}


// race(t, ...)
//    Runs several tasks in parallel, all of which have the same return type.
//    Returns the result of the first to complete. `race<T>()` with no arguments
//    never completes; `race(task<T>& t)` returns `t` itself as a reference.

template <typename T>
inline task<T> race() {
    co_await event(); // never resumes
    throw cotamer_error(cotamer_errc::unreachable);
}

template <typename T>
inline task<T> race(task<T>&& t) {
    return std::move(t);
}

template <typename T>
inline task<T>& race(task<T>& t) {
    return t;
}

template <typename... Ts>
task<common_task_value_type_t<Ts...>> race(Ts&&... ts) {
    detail::race_params_t<Ts...> ax(std::forward<Ts>(ts)...);
    while (true) {
        co_await resolve{};
        size_t ridx = ax.find_resolved();
        if (ridx != sizeof...(ts)) {
            co_return ax.select_value(ridx);
        }
        co_await ax.make_event();
        ax.after_event();
    }
}


// first(t, ...)
//    Runs several tasks in parallel, and returns the result of the first
//    to complete. Returns `std::variant<T...>`. `first()` with no arguments
//    never completes.

inline task<> first() {
    co_await event(); // never resumes
    throw cotamer_error(cotamer_errc::unreachable);
}

template <typename... Ts>
task<std::variant<task_alternative_type_t<Ts>...>> first(Ts&&... ts) {
    detail::race_params_t<Ts...> ax(std::forward<Ts>(ts)...);
    while (true) {
        co_await resolve{};
        size_t ridx = ax.find_resolved();
        if (ridx != sizeof...(ts)) {
            co_return ax.select_variant(ridx);
        }
        co_await ax.make_event();
        ax.after_event();
    }
}


template <typename T>
task<T> forward(task<T> t) {
    if (!t.empty() && !t.done()) {
        t.handle_.promise().forwarded_ = true;
    }
    return t;
}


// driver functions

inline void loop() {
    driver::current->loop();
}

inline bool poll() {
    return driver::current->poll();
}

inline void clear() {
    driver::current->clear();
}

inline uint32_t driver::lock() {
    // The exchange is `seq_cst` for the sake of `migrate_wake()`, which reads
    // `wakefd_` after taking the lock, while `watch_fds()` writes `wakefd_`
    // and then reads `lock_`. With weaker ordering both could miss the
    // other’s write, and the driver would block with work posted to it.
    while (true) {
        uint32_t flags = lock_.load(std::memory_order_relaxed);
        if ((flags & df_lock) == 0
            && lock_.compare_exchange_weak(flags, flags | df_lock, std::memory_order_seq_cst, std::memory_order_relaxed)) {
            return flags;
        }
        detail::spinlock_hint();
    }
}

inline void driver::unlock(uint32_t flags) {
    lock_.store(flags, std::memory_order_release);
}

// Trigger `eh` for this driver and run every coroutine of this driver that
// was waiting on it, directly or through quorums. `driver_trigger` hands
// back one coroutine per call, so call it until none is left. A quorum that
// `eh` triggered posts itself to `triggering_` if it has more to run here;
// those are run before the caller moves on to its next event.
inline void driver::trigger_all(const detail::event_handle& eh) {
    while (auto coh = eh->driver_trigger(this)) {
        coh();
    }
    if (!triggering_.empty()) [[unlikely]] {
        finish_triggering();
    }
}

inline size_t driver::timer_size() const noexcept {
    return timed_.size();
}

inline unsigned driver::nfdctl() const noexcept {
    return nfdctl_;
}

inline const detail::fd_event_set& driver::fds() const noexcept {
    return fds_;
}


// file descriptor functions

namespace detail {

inline unsigned fd_event_set::take_watch_list(int fd, fdevent imask, unsigned epoch) {
    unsigned ufd = fd;
    if (ufd >= fdr_capacity_) {
        return 0U;
    }
    fdrec& fdi = fdrs_[ufd];
    if (!fdi.whead || (epoch && epoch != fdi.epoch)) {
        return 0U;
    }
    // Walk `watchrec` chain in order. Watches intersecting with `imask` are
    // detached, appended to `whead`, and eventually returned; others are
    // preserved.
    unsigned whead = 0U;
    unsigned* wpprev = &whead;
    unsigned wix = fdi.whead;
    unsigned* fdpprev = &fdi.whead;
    fdi.wtail = 0U;
    while (wix) {
        auto& wr = ws_[wix - 1];
        unsigned next = wr.wlink;
        if ((imask & wr.mask) != fdevent::none || wr.ev->empty()) {
            *wpprev = wix;
            wpprev = &wr.wlink;
        } else {
            *fdpprev = fdi.wtail = wix;
            fdpprev = &wr.wlink;
        }
        wix = next;
    }
    *wpprev = *fdpprev = 0U;   // null-terminate both chains
    // If we changed the watchrec chain, queue to update kernel notifier
    if (whead && fdi.update_link == link_clean) {
        fdi.update_link = update_link_;
        update_link_ = ufd + 1;
    }
    return whead;
}

inline event_handle fd_event_set::pop_watch_list_event(unsigned& wix, fdevent mask) {
    unsigned in_wix = wix;
    watchrec& wr = ws_[wix - 1];
    wix = wr.wlink;
    wr.wlink = free_wlink_;
    free_wlink_ = in_wix;
    if (wr.ev && mask != fdevent::none) {
        wr.ev->set_flags(efk_fd, int(mask) << efs_user);
    }
    return std::exchange(wr.ev, nullptr);
}

inline bool fd_event_set::has_update() const noexcept {
    return update_link_ != link_sentinel;
}

inline fdevent fd_event_set::watch_list_mask(unsigned wix) const {
    fdevent mask = fdevent::none;
    while (wix) {
        auto& wr = ws_[wix - 1];
        if (!wr.ev.empty()) {
            mask = mask | wr.mask;
        }
        wix = wr.wlink;
    }
    return mask;
}

inline std::optional<fd_update> fd_event_set::pop_update() noexcept {
    if (update_link_ == link_sentinel) {
        return std::nullopt;
    }
    unsigned ufd = update_link_ - 1;
    fdrec& fdi = fdrs_[ufd];
    update_link_ = fdi.update_link;
    fdi.update_link = link_clean;
    auto mask = watch_list_mask(fdi.whead);
    unsigned epoch = fdi.epoch;
    if (mask == fdevent::none) {
        ++fdi.epoch;
    } else if (epoch < user_epoch) { // epoch 1 is reserved for internal FDs
        fdi.epoch = epoch = user_epoch;
    }
    return {{int(ufd), mask, epoch}};
}

inline std::optional<fd_update> fd_event_set::next_known(int fd) const noexcept {
    unsigned ufd = fd + 1;
    if (ufd >= fdr_capacity_) {
        return std::nullopt;
    }
    const fdrec* fdrp = fdrs_ + ufd;
    while (true) {
        if (fdrp->known()) {
            return {{int(ufd), watch_list_mask(fdrp->whead), fdrp->epoch}};
        }
        if (++ufd == fdr_capacity_) {
            return std::nullopt;
        }
        ++fdrp;
    }
}

inline size_t fd_event_set::active_watch_count() const noexcept {
    size_t n = ws_.size();
    for (unsigned wix = free_wlink_; wix; wix = ws_[wix - 1].wlink) {
        --n;
    }
    return n;
}

inline fdevent fd_event_set::fd_mask(int fd) const noexcept {
    unsigned ufd = fd;
    if (ufd >= fdr_capacity_) {
        return fdevent::none;
    }
    return watch_list_mask(fdrs_[ufd].whead);
}

}


// fd methods

inline fd::fd(int fileno)
    : body_(fileno >= 0 ? new detail::fd_body(fileno) : nullptr) {
}

inline fd::fd(const fd& x) noexcept
    : body_(x.body_) {
    if (body_) {
        body_->ref();
    }
}

inline fd::fd(fd&& x) noexcept
    : body_(std::exchange(x.body_, nullptr)) {
}

inline fd& fd::operator=(const fd& x) {
    if (body_ != x.body_) {
        if (x.body_) {
            x.body_->ref();
        }
        if (body_) {
            body_->deref();
        }
        body_ = x.body_;
    }
    return *this;
}

inline fd& fd::operator=(fd&& x) noexcept {
    if (this != &x) {
        if (body_) {
            body_->deref();
        }
        body_ = std::exchange(x.body_, nullptr);
    }
    return *this;
}

inline fd::~fd() {
    if (body_) {
        body_->deref();
    }
}

inline int fd::fileno() const noexcept {
    return body_ ? body_->fileno() : -1;
}

inline bool fd::valid() const noexcept {
    return fileno() >= 0;
}

inline fd::operator bool() const noexcept {
    return fileno() >= 0;
}

inline void fd::close() {
    if (body_) {
        body_->close(false);
    }
}


// mutex functions

template <bool shared>
inline mutex_guard<shared> mutex::lock_p() {
    return mutex_guard<shared>(*this, lock_impl(shared, false));
}

template <bool shared>
inline bool mutex::try_lock_p() {
    latch_type expected, desired;
    if constexpr (shared) {
        expected = latch_.load(std::memory_order_relaxed);
        if (expected & (mf_latch | mfm_next | mf_lock_excl)) {
            return false;
        }
        desired = expected + mf_lock_shared;
    } else {
        expected = 0;
        desired = mf_lock_excl;
    }
    return latch_.compare_exchange_strong(expected, desired, std::memory_order_acquire, std::memory_order_relaxed);
}

template <bool shared>
inline void mutex::unlock_p() {
    latch_type l = latch_.load(std::memory_order_relaxed);
    if constexpr (shared) {
        // Fast-path unlock: not latched, no shared waiter, locked in shared
        // mode, and if there is an exclusive waiter, still locked afterwards.
        if (!(l & (mf_latch | mf_next_shared))
            && l >= ((l & mf_next_excl) ? 2 * mf_lock_shared : mf_lock_shared)
            && latch_.compare_exchange_strong(l, l - mf_lock_shared, std::memory_order_release, std::memory_order_relaxed)) {
            return;
        }
    } else {
        // Fast-path unlock: locked in exclusive mode, not latched, no waiter.
        if (l == mf_lock_excl
            && latch_.compare_exchange_strong(l, 0, std::memory_order_release, std::memory_order_relaxed)) {
            return;
        }
    }
    // Everything else, including a mutex that is not locked, goes here.
    unlock_impl(shared);
}

inline unique_lock mutex::lock() {
    return lock_p<false>();
}

inline bool mutex::try_lock() {
    return try_lock_p<false>();
}

inline void mutex::unlock() {
    return unlock_p<false>();
}

inline shared_lock mutex::lock_shared() {
    return lock_p<true>();
}

inline bool mutex::try_lock_shared() {
    return try_lock_p<true>();
}

inline void mutex::unlock_shared() {
    return unlock_p<true>();
}

inline auto mutex::latch() -> latch_type {
    while (true) {
        latch_type l = latch_.load(std::memory_order_relaxed);
        if (!(l & mf_latch)
            && latch_.compare_exchange_weak(l, l | mf_latch, std::memory_order_acquire, std::memory_order_relaxed)) {
            return l & ~mfm_next;
        }
        detail::spinlock_hint();
    }
}

inline void mutex::unlatch(latch_type l) {
    if (!waiters_.empty()) {
        bool fws = waiters_.front()->relaxed_flags() & detail::ef_mutex_shared;
        l += fws ? mf_next_shared : mf_next_excl;
    }
    latch_.store(l, std::memory_order_release);
}


template <bool shared>
inline mutex_guard<shared>::mutex_guard(mutex_type& m, uintptr_t pending) noexcept
    : m_(&m), pending_(pending) {
}

template <bool shared>
inline mutex_guard<shared>::mutex_guard(mutex_type& m, std::defer_lock_t) noexcept
    : m_(&m), pending_(0) {
}

template <bool shared>
inline mutex_guard<shared>::mutex_guard(mutex_type& m, std::try_to_lock_t) noexcept
    : m_(&m), pending_(m.try_lock_p<shared>() ? 1 : 0) {
}

template <bool shared>
inline mutex_guard<shared>::mutex_guard(mutex_type& m, std::adopt_lock_t) noexcept
    : m_(&m), pending_(1) {
}

template <bool shared>
inline mutex_guard<shared>::mutex_guard(mutex_guard&& x) noexcept
    : m_(std::exchange(x.m_, nullptr)), pending_(std::exchange(x.pending_, 0)) {
}

template <bool shared>
inline mutex_guard<shared>::~mutex_guard() {
    reset();
}

// Unlock if owned and drop any pending request.
template <bool shared>
inline void mutex_guard<shared>::reset() noexcept {
    if (m_) {
        m_->drop_request(pending_, shared);
    }
    pending_ = 0;
}

template <bool shared>
inline mutex_guard<shared>& mutex_guard<shared>::operator=(mutex_guard<shared>&& x) noexcept {
    if (&x != this) {
        reset();
        m_ = std::exchange(x.m_, nullptr);
        pending_ = std::exchange(x.pending_, 0);
    }
    return *this;
}

template <bool shared>
inline void mutex_guard<shared>::swap(mutex_guard<shared>& x) noexcept {
    if (&x != this) {
        std::swap(m_, x.m_);
        std::swap(pending_, x.pending_);
    }
}

// Bring `pending_` up to date. A request that the mutex granted becomes
// plain ownership. A request becomes nothing if it was triggered by hand,
// which grants nothing, or if it is droppable and every copy of the event
// that `lock()` returned is gone. (`const` because `owns_lock()` is; a guard
// is not meant to be shared between threads.)
template <bool shared>
inline void mutex_guard<shared>::resolve() const noexcept {
    if (pending_ > 1) {
        auto eb = reinterpret_cast<detail::event_body*>(pending_);
        auto ef = eb->relaxed_flags();
        if (ef & detail::ef_mutex_granted) {
            detail::event_handle{eb};
            pending_ = 1;
        } else if ((ef & detail::ef_triggered)
                   || ((ef & detail::ef_mutex_droppable)
                       && eb->refcount_.load(std::memory_order_relaxed) <= 2)) {
            pending_ = m_->drop_request(pending_, -1);
        }
    }
}

// Give up a request that has not been granted. If the grant got there first,
// the guard owns the lock.
template <bool shared>
inline void mutex_guard<shared>::abandon() noexcept {
    if (pending_ > 1) {
        pending_ = m_->drop_request(pending_, -1);
    }
}

template <bool shared>
inline bool mutex_guard<shared>::owns_lock() const noexcept {
    resolve();
    return pending_ == 1;
}

// Return the request to wait for, which is empty if the guard owns the lock.
// A guard that is neither in line nor owns the lock gets in line, with a
// droppable request if `droppable`. A droppable request is the guard’s
// to start: asking for one when the guard is already in line or owns the lock
// is an error.
template <bool shared>
inline detail::event_handle mutex_guard<shared>::lock_request(bool droppable) {
    if (!m_) {
        throw std::system_error(std::make_error_code(std::errc::operation_not_permitted));
    }
    resolve();
    if (!pending_) {
        pending_ = m_->lock_impl(shared, droppable);
        if (droppable && pending_ > 1) {
            // `lock_impl` has counted this reference
            return detail::event_handle{reinterpret_cast<detail::event_body*>(pending_)};
        }
    } else if (droppable) {
        throw std::system_error(std::make_error_code(std::errc::resource_deadlock_would_occur));
    }
    if (pending_ == 1) {
        return {};
    }
    auto eb = reinterpret_cast<detail::event_body*>(pending_);
    eb->ref();
    return detail::event_handle{eb};
}

template <bool shared>
inline event mutex_guard<shared>::lock() {
    return lock_request(true);
}

template <bool shared>
inline bool mutex_guard<shared>::try_lock() {
    if (!m_) {
        throw std::system_error(std::make_error_code(std::errc::operation_not_permitted));
    }
    resolve();
    if (pending_) {
        throw std::system_error(std::make_error_code(std::errc::resource_deadlock_would_occur));
    }
    pending_ = m_->try_lock_p<shared>() ? 1 : 0;
    return pending_ != 0;
}

template <bool shared>
inline void mutex_guard<shared>::unlock() {
    if (!owns_lock()) {
        throw std::system_error(std::make_error_code(std::errc::operation_not_permitted));
    }
    reset();
}

// Give up the mutex without unlocking. A still-pending request is dropped:
// its event triggers without a grant.
template <bool shared>
inline auto mutex_guard<shared>::release() noexcept -> mutex_type* {
    if (m_) {
        // if the request was granted, the caller now holds the mutex
        m_->drop_request(pending_, -1);
    }
    pending_ = 0;
    return std::exchange(m_, nullptr);
}


namespace detail {
template <bool shared>
inline task_mutex_guard_awaiter<shared> task_promise_base::await_transform(mutex_guard<shared> guard) {
    return task_mutex_guard_awaiter<shared>{{guard.lock_request(false), nullptr}, std::move(guard)};
}

inline task_mutex_guard_awaiter<false> task_promise_base::await_transform(mutex& m) {
    return await_transform(m.lock());
}
}


// Statistics

inline detail::describe_task_awaiter describe(const std::string& description) {
    return detail::describe_task_awaiter{description};
}


// String helpers

namespace strings {

inline bool ieq(const char* a, const char* b, size_t count) noexcept {
    for (; count != 0; ++a, ++b, --count) {
        char ach = *a, bch = *b;
        if (ach >= 'A' && ach <= 'Z') {
            ach += 32; // make lower case
        }
        if (bch >= 'A' && bch <= 'Z') {
            bch += 32;
        }
        if (ach != bch) {
            return false;
        }
    }
    return true;
}

inline bool ieq(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && ieq(a.data(), b.data(), a.size());
}

inline std::string_view trim_hws(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

}


// JSON helpers

namespace detail {
template <typename T>
concept nlohmann_basic_json_type = requires {
    typename T::template json_serializer<int, void>;
};
}

}
