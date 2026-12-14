#pragma once
#include <atomic>
#include <cassert>
#include <chrono>
#include <coroutine>
#include <deque>
#include <exception>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>
#include <sys/types.h>
#include <sys/socket.h>
#include "cotamer/small_vector.hh"
#include "cotamer/timer_heap.hh"

// cotamer/cotamer.hh
//    Public interface to the Cotamer coroutine library.

// Define COTAMER_STATS to 1 to collect statistics.
// #define COTAMER_STATS 1

namespace cotamer {

// fdevent - file descriptor event types

enum class fdevent {
    read = 1, write = 2, close = 4,
    read_write = 3, read_close = 5, write_close = 6,
    none = 0, all = 7
};
inline fdevent operator&(fdevent a, fdevent b) { return static_cast<fdevent>(int(a) & int(b)); }
inline fdevent operator|(fdevent a, fdevent b) { return static_cast<fdevent>(int(a) | int(b)); }
inline fdevent& operator|=(fdevent& a, fdevent b) { a = a | b; return a; }
inline bool operator!(fdevent e) { return e == fdevent::none; }

}
#include "cotamer/event_handle.hh"
namespace cotamer {

// event
//    A one-shot signal. Starts untriggered; once triggered, it stays triggered
//    forever. Coroutines suspend on events with `co_await`. Events are
//    reference-counted and cheaply copyable: copies share the same underlying
//    signal.

class event {
public:
    inline event();
    inline event(detail::event_handle ev);
    explicit inline event(nullptr_t);          // construct already-triggered event
    ~event() = default;
    event(const event&) = default;
    event(event&&) = default;
    event& operator=(const event&) = default;
    event& operator=(event&&) = default;

    inline bool triggered() const noexcept;    // has triggered
    inline bool idle() const noexcept;         // has no listeners
    inline bool empty() const noexcept;        // can be garbage collected

    inline int user_flags() const noexcept;
    inline void set_user_flags(int fl);

    inline bool trigger();
    inline event& arm();

    inline bool operator==(const event&) const noexcept;
    inline bool operator!=(const event&) const noexcept;

    inline const detail::event_handle& handle() const& noexcept;
    inline detail::event_handle&& handle() && noexcept;
    std::string debug_info() const;

private:
    detail::event_handle ep_;
};

// triggered_event - return an event that is already triggered().
inline event triggered_event() {
    return event{nullptr};
}


// task<T>
//    A coroutine that produces a value of type T (or void). Tasks start
//    running eagerly when called. To retrieve the result, `co_await` the task;
//    this suspends the caller until the task completes. A task can also be
//    detached (with `detach()`), in which case it runs to completion
//    independently and its result is discarded.
//
//    Tasks support lazy execution via `interest{}`. A task that `co_await`s
//    `interest{}` suspends until someone expresses interest in its result
//    (by `co_await`ing the task or calling `start()`).

template <typename T = void>
class [[nodiscard]] task {
public:
    using promise_type = detail::task_promise<T>;
    using handle_type = std::coroutine_handle<promise_type>;

    inline task() noexcept = default;  // construct empty task
    explicit inline task(handle_type handle) noexcept;
    inline task(event e) noexcept requires std::is_void_v<T>;
    inline task(task&& x) noexcept;
    inline task& operator=(task&& x) noexcept;
    task(const task&) = delete;
    task& operator=(const task&) = delete;
    inline ~task();

    inline explicit operator bool() const noexcept;
    inline bool empty() const noexcept;

    inline void start();               // start task if waiting for interest{}
    inline void detach();              // coroutine will survive task<> deletion
    inline bool done() const;          // has coroutine completed?
    inline bool resolvable() const;    // is coroutine completed or awaiting resolve{}?
    inline bool resolve();             // resume resolve{}, then test done()
    inline event resolution();         // event that triggers on resolvable()
    [[deprecated("Prefer task::resolution()")]]
    inline event completion();
    inline void destroy();             // destroy associated coroutine

    detail::task_awaiter<T> operator co_await() const noexcept;

    inline const promise_type* promise_ptr() const noexcept;
    inline promise_type* promise_ptr() noexcept;

private:
    friend struct detail::task_promise<T>;
    friend task<T> forward<>(task<T>);
    handle_type handle_;
};


// Sentinel types used with `co_await`:
// co_await interest{} — suspend until someone awaits this task
// co_await interest_event{} — obtain the interest event without suspending
// co_await resolve{} - suspend until someone can consume the value of this task
struct interest {};
struct interest_event {};
struct resolve {};

// Event combinators.
// any(e1, e2, ...) — triggers when any one of its arguments triggers.
// all(e1, e2, ...) — triggers when all of its arguments have triggered.
// Arguments can be events or `interest{}` (a lazy-start placeholder).
template <typename... Es> inline event any(Es&&... es);
template <typename... Es> inline event all(Es&&... es);

// race(task...) — run several tasks, all of the same type, and return the
// result of the first one that completes.
template <typename... Ts>
task<common_task_value_type_t<Ts...>> race(Ts&&... rest);
template <typename T>
task<T> race();             // never completes

// attempt(task, events...) — race a task against events. Returns the task's
// result, wrapped in std::optional, if the task completes first, or
// std::nullopt if one of the events triggers first.
template <typename T, typename... Es>
task<std::optional<task_attempt_type_t<T>>> attempt(T&& t, Es&&... es);

// attempt(lock, events...) — wait for a mutex until one of the events
// triggers. `lock` is a mutex, or a lock guard passed by value, such as the
// result of `mutex.lock()`. Returns a guard that owns the mutex if the mutex
// was acquired first. Otherwise, the returned guard does not own the mutex
// and has left the mutex's queue.
template <bool shared, typename... Es>
task<mutex_guard<shared>> attempt(mutex_guard<shared>&& guard, Es&&... es);
template <bool shared, typename... Es>
task<mutex_guard<shared>> attempt(mutex_guard<shared>& guard, Es&&... es) = delete;
template <typename... Es>
task<unique_lock> attempt(mutex& m, Es&&... es);

// first(task...) — run several tasks and return the result of the first one
// that completes, wrapped in std::variant.
template <typename... Ts>
task<std::variant<task_alternative_type_t<Ts>...>> first(Ts&&... ts);

// forward(t) — forward t’s resolution points into the current coroutine.
template <typename T>
task<T> forward(task<T> t);


// driver
//    The event loop. Maintains a queue of ready coroutines, a queue of
//    “asap” events (triggered before the next time step), and a timer heap.
//    Time is simulated: the clock advances by one tick per coroutine
//    resumption, and jumps forward to the next timer when idle.
//
//    Each thread has its own driver stored in `driver::current`. The free
//    functions `now()`, `after()`, `loop()`, etc. delegate to it.

using system_time_point = std::chrono::system_clock::time_point;
using steady_time_point = std::chrono::steady_clock::time_point;
using duration = std::chrono::steady_clock::duration;

enum class clock { virtual_time = 0, real_time };

class driver {
public:
    driver();
    ~driver();
    driver(const driver&) = delete;
    driver(driver&&) = delete;
    driver& operator=(const driver&) = delete;
    driver& operator=(driver&&) = delete;

    inline cotamer::clock clock() const noexcept;
    inline void set_clock(cotamer::clock);

    inline system_time_point now() noexcept;        // current system time (might go backwards)
    inline steady_time_point steady_now() noexcept; // time since boot (monotonic)
    inline void step_time() noexcept;

    inline bool empty() const noexcept;
    void keepalive(event);

    inline void asap(event);
    inline event asap();

    inline void at(steady_time_point t, event);
    inline event at(steady_time_point t);
    inline void at(system_time_point t, event);
    inline event at(system_time_point t);
    inline void after(duration d, event);
    inline event after(duration d);
    template <typename Rep, typename Period>
    inline void after(const std::chrono::duration<Rep, Period>&, event);
    template <typename Rep, typename Period>
    inline event after(const std::chrono::duration<Rep, Period>&);

    inline event file_event(const cotamer::fd& f, fdevent mask);
    inline void notify_close(int base_fileno, bool stale = false);

    event at_signal(int signo);
    event at_signal_weak(int signo);

    inline void loop();
    inline bool poll();

    void clear();
    inline bool clearing() const noexcept;
    inline unsigned loop_session() const noexcept;

    // introspection
    inline size_t timer_size() const noexcept;
    inline unsigned nfdctl() const noexcept;
    inline const detail::fd_event_set& fds() const noexcept;

    // Pointer to the current thread's driver. Drivers are never freed: when
    // a thread exits, its driver is retired, and a later thread may reuse
    // it. The pointer stays valid while the driver retires, so coroutines
    // that are unwound then can still use it.
    class current_ptr {
    public:
        inline current_ptr();
        inline ~current_ptr();
        current_ptr(const current_ptr&) = delete;
        current_ptr& operator=(const current_ptr&) = delete;
        driver* get() const noexcept { return drv_; }
        driver* operator->() const noexcept { return drv_; }
        driver& operator*() const noexcept { return *drv_; }
        explicit operator bool() const noexcept { return drv_ != nullptr; }
    private:
        driver* drv_;
    };
    static thread_local current_ptr current;

private:
    friend struct detail::event_body;
    friend struct detail::fd_body;
    friend class driver_guard;
    friend struct detail::task_promise_base;
    friend struct detail::task_final_awaiter;
    friend void reset();
    friend void set_clock(cotamer::clock);

    steady_time_point snow_;
    bool real_time_ = false;
    int guard_count_ = 0;
    // Incremented when the driver is retired. A coroutine created in an
    // earlier incarnation belongs to a thread that has exited; it is never
    // resumed, not even to unwind.
    unsigned incarnation_ = 0;
    // Identifies the currently running loop. Incremented once when `clear()`
    // starts and again when it completes; an odd value means the driver is
    // actively clearing. Accessed only by the driver’s thread. A coroutine
    // that suspended in an earlier session is unwound when it resumes.
    unsigned loop_session_ = 0;
    std::deque<detail::event_handle> asap_;
    timer_heap<detail::event_handle> timed_;
    // Quorums that `trigger_all` must come back to because they have more
    // coroutines to run here. Empty unless `trigger_all` is running.
    std::deque<detail::event_handle> triggering_;
    // One coroutine per `keepalive()` event. Each holds a `driver_guard`
    // until this driver has processed its event’s trigger.
    std::vector<task<>> keepalives_;

    static constexpr uint32_t df_lock = 1;
    static constexpr uint32_t df_nonempty = 2;
    static constexpr uint32_t df_retired = 4;   // no thread to wake
    std::atomic<uint32_t> lock_ = 0;
    std::atomic<int> wakefd_ = -1;
    std::vector<detail::event_handle> migrate_;
    std::vector<int> migrate_fd_close_;

    int pollfd_ = -1;           // kqueue/epoll fd; poll(): wake pipe read end
    int internal_wakefd_ = -1;  // epoll: eventfd; poll(): wake pipe write end
    unsigned nfdctl_ = 0;
    std::vector<uint64_t> fdctl_;
    detail::fd_event_set fds_;
    detail::signal_set* signals_ = nullptr;
    bool signal_waiting_ = false;      // a non-weak signal wait exists

    static std::atomic<bool> global_real_time;

    // retired drivers, linked by `next_retired_`; `retired_lock` is a
    // spinlock
    driver* next_retired_ = nullptr;
    static std::atomic<bool> retired_lock;
    static driver* retired;
    static driver* acquire();
    void retire();

    static constexpr size_t asap_quota = 0x1000; // run at most 4096 ASAP tasks per poll()

    inline uint32_t lock();
    inline void unlock(uint32_t flags);
    inline void trigger_all(const detail::event_handle& eh);
    void finish_triggering();

    void migrate_asap(detail::event_handle eh);
    void migrate_fd_close(int base_fd);
    inline void migrate_wake();
    void finish_migrate();

    inline int pollfd();
    void hard_pollfd();
    void apply_fd_update(detail::fd_batch&, const detail::fd_update&);
    bool watch_fds(detail::fd_batch&, duration timeout);

    enum class looptype { complete, poll };
    bool loop(looptype);

    void process_clearing();
    void reinitialize();

    event add_signal_wait(int signo, bool weak);
    void deliver_signals(bool all = false);
    bool cull_signals();
    void close_signals();
};


// Time and scheduling functions (operate on driver::current)

inline void set_clock(clock);
inline void loop();                    // run event loop until quiescent
inline bool poll();                    // run event loop once without blocking
inline void clear();                   // cancel all pending events
void reset();                          // clear driver and restore initial state

inline system_time_point now() noexcept;
inline steady_time_point steady_now() noexcept;
inline void step_time() noexcept;

inline void keepalive(event);          // loop continues until event triggers

inline event asap();                   // triggers before next time step

inline event after(duration);          // triggers after a delay
template <typename Rep, typename Period>
inline event after(const std::chrono::duration<Rep, Period>&);
inline event at(steady_time_point);    // triggers at an absolute time
inline event at(system_time_point);    // triggers at an absolute system time

inline event at_signal(int signo);     // triggers when the process receives `signo`
inline event at_signal_weak(int signo); // same, but doesn't keep loop() running


// driver_guard
//    Keeps the driver loop alive as long as it exists. Use when waiting
//    for an event invisible to the driver — e.g., an event triggered on
//    a different thread.

class driver_guard {
public:
    inline driver_guard();
    inline driver_guard(driver_guard&&);
    inline driver_guard& operator=(driver_guard&&);
    driver_guard(const driver_guard&) = delete;
    driver_guard& operator=(const driver_guard&) = delete;
    inline ~driver_guard();

private:
    driver* drv_;
    unsigned loop_session_ = 0;

    inline void release();
};


// fd
//    A reference-counted file descriptor with RAII close semantics. When
//    the last strong reference is dropped, the underlying fd is closed and
//    all associated events (readable, writable, closed) are triggered.
//    Use close() to close early.

class fd {
public:
    fd() = default;
    explicit inline fd(int fileno);
    inline fd(const fd&) noexcept;
    inline fd(fd&&) noexcept;
    inline fd& operator=(const fd&);
    inline fd& operator=(fd&&) noexcept;
    inline ~fd();

    int fileno() const noexcept;               // underlying file descriptor
    bool valid() const noexcept;               // is `fd` open?
    explicit operator bool() const noexcept;
    void close();                              // close `fd`

    detail::fd_body* body() const noexcept { return body_; }

private:
    detail::fd_body* body_ = nullptr;
};

inline event file_event(const fd&, fdevent mask);
inline event readable(const fd&);      // triggers when `read(fd)` won't block
inline event writable(const fd&);      // triggers when `write(fd)` won't block
inline event closed(const fd&);        // triggers when `fd` errors or closes


// File-related functions

inline void ignore_sigpipe();
inline void set_nonblocking(int fileno);
inline void set_nonblocking(const fd& f);
inline void set_cloexec(int fileno, bool on = true);
inline void set_cloexec(const fd& f, bool on = true);

using ioresult = std::expected<size_t, std::error_code>;
inline task<ioresult> read_once(fd f, void* buf, size_t count);
inline task<ioresult> write_once(fd f, const void* buf, size_t count);
inline task<ioresult> read(fd f, void* buf, size_t count);
inline task<ioresult> write(fd f, const void* buf, size_t count);
task<ioresult> writev(fd f, const iovec* iov, size_t iovcnt);

task<ioresult> recvmsg(fd f, msghdr* msg, int flags);
task<ioresult> sendmsg(fd f, const msghdr* msg, int flags);
inline task<ioresult> recv(fd f, void* buf, size_t count, int flags = 0);
inline task<ioresult> send(fd f, const void* buf, size_t count, int flags = 0);
inline task<ioresult> sendv(fd f, const iovec* iov, size_t iovcnt, int flags = 0);
inline task<ioresult> send_all(fd f, const void* buf, size_t count, int flags = 0);
inline task<ioresult> sendv_all(fd f, const iovec* iov, size_t iovcnt, int flags = 0);
inline task<ioresult> recvfrom(fd f, void* buf, size_t count, sockaddr* addr, socklen_t* addrlen, int flags = 0);
inline task<ioresult> sendto(fd f, const void* buf, size_t count, const sockaddr* addr, socklen_t addrlen, int flags = 0);
[[deprecated("Use cot::recv")]] inline task<ioresult> recv_once(fd f, void* buf, size_t count);
[[deprecated("Use cot::send")]] inline task<ioresult> send_once(fd f, const void* buf, size_t count);

inline task<> connect(fd f, const struct sockaddr* addr, socklen_t len);
inline task<fd> accept(fd listen_fd);

using fd_list = small_vector<fd, 3>;
task<fd_list> tcp_listen_all(std::string address, int backlog = 128, size_t max = 0);
task<fd> tcp_listen(std::string address, int backlog = 128);
task<fd> tcp_connect(std::string address);
inline task<fd> tcp_accept(fd listen_fd);

task<fd_list> udp_listen_all(std::string address, size_t max = 0);
task<fd> udp_listen(std::string address);
task<fd> udp_connect(std::string address);

// DNS resolution errors throw `std::system_error` with this category and error
// code is an `EAI_*` value.
const std::error_category& getaddrinfo_error_category() noexcept;


// mutex, unique_lock, shared_lock
//    Event-driven mutual exclusion for coroutines. `mutex` provides exclusive
//    or shared access to a resource controlled by task suspension. A lock is
//    always held through a guard: `unique_lock` and `shared_lock` are RAII
//    wrappers resembling their standard counterparts. `mutex.lock()` returns
//    a guard that owns the lock or has a place in line for it, and
//    `co_await` on that guard waits until it owns the lock. For instance:
//        cot::unique_lock guard(co_await mutex.lock());
//    When that guard goes out of scope the mutex will automatically unlock.
//    `try_lock()` and `unlock()` are the only operations without a guard.

class mutex {
public:
    inline mutex() = default;
    mutex(const mutex&) = delete;
    mutex(mutex&&) = delete;
    mutex& operator=(const mutex&) = delete;
    mutex& operator=(mutex&&) = delete;
    inline ~mutex() = default;

    inline unique_lock lock();
    [[nodiscard]] inline bool try_lock();
    inline void unlock();

    inline shared_lock lock_shared();
    [[nodiscard]] inline bool try_lock_shared();
    inline void unlock_shared();

private:
    using latch_type = unsigned;
    static constexpr latch_type mf_latch = 1;         // latch bit for multithreading
    static constexpr latch_type mf_next_excl = 2;     // next in line wants exclusive
    static constexpr latch_type mf_next_shared = 4;   // next in line wants shared
    static constexpr latch_type mfm_next = 6;         // either mf_next_excl or mf_next_shared
    static constexpr latch_type mf_lock_excl = 8;     // exclusive lock held
    static constexpr latch_type mf_lock_shared = 16;  // added once per shared lock held

    // protects waiters_, tracks information about lock
    std::atomic<latch_type> latch_ = 0;          // see mf_ constants
    // queue of events waiting for mutex; see `lock_impl`
    std::deque<detail::event_handle> waiters_;

    inline latch_type latch();
    inline void unlatch(latch_type);
    inline bool allow(bool shared, latch_type) const noexcept;
    [[nodiscard]] inline latch_type notify_locked(latch_type);
    uintptr_t lock_impl(bool shared, bool droppable);
    void unlock_impl(bool shared);
    bool drop_request(uintptr_t pending, int shared);

    template <bool shared> inline mutex_guard<shared> lock_p();
    template <bool shared> [[nodiscard]] inline bool try_lock_p();
    template <bool shared> inline void unlock_p();

    template <bool shared> friend class mutex_guard;
};


// unique_lock, shared_lock
//    RAII lock guards for cotamer::mutex. A guard owns the lock, has a place
//    in line for it, or neither. `guard.lock()` gets in line and returns an
//    event that triggers when the guard owns the lock; that request lasts as
//    long as some copy of the event does. Destroying the guard unlocks the
//    mutex or gives up the place in line. The event also triggers, without
//    granting the lock, when the guard gives up its place or when the event
//    is triggered by hand.
//
//    A mutex is thread-safe, but a guard is not: like `std::unique_lock`,
//    use it from one thread at a time. The events `guard.lock()` returns are
//    ordinary events and may be used from other threads, with one caveat. If
//    the guard is awaited again (`co_await std::move(guard)` or `attempt`)
//    just as another thread drops the last other copy of its event, the wait
//    can end without the lock.

template <bool shared>
class [[nodiscard]] mutex_guard {
public:
    using mutex_type = cotamer::mutex;

    mutex_guard() noexcept = default;
    inline mutex_guard(mutex_type&, std::defer_lock_t) noexcept;
    inline mutex_guard(mutex_type&, std::try_to_lock_t) noexcept;
    inline mutex_guard(mutex_type&, std::adopt_lock_t) noexcept;
    inline mutex_guard(mutex_guard<shared>&&) noexcept;
    inline mutex_guard<shared>& operator=(mutex_guard<shared>&&) noexcept;
    mutex_guard(const mutex_guard<shared>&) = delete;
    mutex_guard<shared>& operator=(const mutex_guard<shared>&) = delete;
    inline ~mutex_guard();

    [[nodiscard]] inline event lock();
    [[nodiscard]] inline bool try_lock();
    inline void unlock();

    inline void swap(mutex_guard<shared>&) noexcept;
    inline mutex_type* release() noexcept;

    mutex_type* mutex() const noexcept { return m_; }
    inline bool owns_lock() const noexcept;
    explicit operator bool() const noexcept { return owns_lock(); }

private:
    mutex_type* m_ = nullptr;
    // 0: not owned; 1: owned; >1: an `event_body*` this guard holds a
    // reference to, the guard's request in the mutex's queue: owned once the
    // mutex grants it. See `resolve()`.
    mutable uintptr_t pending_ = 0;

    inline mutex_guard(mutex_type&, uintptr_t) noexcept;
    inline void resolve() const noexcept;
    inline void reset() noexcept;
    inline void abandon() noexcept;
    inline detail::event_handle lock_request(bool droppable);

    friend class cotamer::mutex;
    friend struct detail::task_promise_base;
    template <bool s, typename... Es>
    friend task<mutex_guard<s>> detail::attempt_lock(mutex_guard<s>, Es&&...);
};



// Error codes and exception type

enum class cotamer_errc {
    cross_driver_await = 1,
    empty_await = 2,
    unreachable = 3,
    bad_unlock = 4
};

struct cotamer_error : std::logic_error {
    explicit cotamer_error(cotamer_errc ec);
    inline cotamer_errc code() const noexcept { return errc_; }

private:
    cotamer_errc errc_;
    static constexpr const char* message(cotamer_errc ec) noexcept;
};


// Statistics

#if COTAMER_STATS
struct statistics {
    std::atomic<size_t> promises_allocated;
    std::atomic<size_t> promises_destroyed;
    std::atomic<size_t> events_allocated;
    std::atomic<size_t> events_destroyed;
};
extern statistics stats;
#endif

// co_await cot::describe(str) - associate str with current task promise
// (noop unless COTAMER_STATS)
inline detail::describe_task_awaiter describe(const std::string&);


// String helpers

namespace strings {
// Are the first `count` characters of `a` and `b` equal, ignoring ASCII case?
inline bool ieq(const char* a, const char* b, size_t count) noexcept;

// Are `a` and `b` equal, ignoring ASCII case?
inline bool ieq(std::string_view a, std::string_view b) noexcept;

// Trim horizontal whitespace (SP/TAB) from `s`
inline std::string_view trim_hws(std::string_view s) noexcept;
}


// Metaprogramming

template <typename T> struct is_task : public std::false_type { };
template <typename T> struct is_task<task<T>> : public std::true_type { };
template <typename T> constexpr bool is_task_v = is_task<T>::value;
template <typename T>
inline constexpr bool is_task_value(const T&) noexcept {
    return is_task_v<T>;
}
template <typename T> concept task_type = is_task_v<T>;

}

#include "cotamer/cotamer_impl.hh"
#include "cotamer/io.hh"
