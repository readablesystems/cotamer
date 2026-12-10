#include "cotamer/cotamer.hh"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>

// Many of the tests in this file were written with, or by, Claude Code.
// Thanks, Claude Code!

namespace cot = cotamer;
using namespace std::chrono_literals;
bool test_incomplete = false;

// soft_assert - a version of `assert` that does not call abort()
// To be used temporarily on tests that are known to fail.
#define soft_assert(x) soft_assert_f(x, #x, __func__, __FILE__, __LINE__);
static bool soft_assert_failed = false;
void soft_assert_f(bool x, const char* description, const char* func, const char* file, int line) {
    if (!x) {
        std::cerr << "Soft assertion failed: (" << description << "), function " << func << ", file " << file << ", line " << line << ".\n";
        soft_assert_failed = true;
    }
}


cot::task<int> h() {
    co_await cot::after(1h);
    co_return 10;
}

cot::task<> f() {
    co_await cot::all(cot::asap(), cot::after(12h));
    std::cerr << cot::now() << ": f1\n";
    co_await cot::all(cot::asap(), cot::after(24h));
    std::cerr << cot::now() << ": f\n";
}

cot::task<> g() {
    co_await cot::any(cot::asap(), cot::after(24h));
    std::cerr << cot::now() << ": g\n";
    co_await cot::after(1h);
    std::cerr << cot::now() << ": g'\n";
    auto z = co_await h();
    std::cerr << cot::now() << ": " << z << "\n";
}

// TEST: Synchronous task completion (no suspension)
cot::task<int> immediate() {
    co_return 42;
}
cot::task<> test_sync() {
    auto start = cot::now();
    auto z = co_await immediate();
    std::cerr << "sync: " << z << "\n";
    assert(z == 42 && start == cot::now());
}

// TEST: Exception propagation
cot::task<int> throwing() {
    co_await cot::after(1h);
    throw std::runtime_error("boom");
    co_return 0;
}
cot::task<> test_exception() {
    auto start = cot::now();
    try {
        (void) co_await throwing();
        assert(false && "BUG: should not reach here");
    } catch (const std::runtime_error& e) {
        std::cerr << "caught: " << e.what() << "\n";
    }
    assert(cot::now() - start >= 1h);
}

// TEST: Deep task chain
cot::task<int> chain(int n) {
    co_await cot::after(1h);
    if (n > 0) {
        auto v = co_await chain(n - 1);
        co_return v + 1;
    }
    co_return 0;
}
cot::task<> test_chain() {
    auto start = cot::now();
    auto z = co_await chain(5);
    std::cerr << "chain: " << z << "\n";
    assert(z == 5);
    assert(cot::now() - start >= 6h && cot::now() - start < 7h);
}

// TEST: any() cleanup — losing event fires later
cot::task<> test_any_cleanup() {
    auto start = cot::now();
    co_await cot::any(cot::after(1h), cot::after(100h));
    std::cerr << cot::now() << ": any_cleanup done\n";
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
}

// TEST: all() with 3 events at different times
cot::task<> test_all_multi() {
    auto start = cot::now();
    co_await cot::all(cot::after(1h), cot::after(2h), cot::after(3h));
    std::cerr << cot::now() << ": all3 done\n";
    assert(cot::now() - start >= 3h && cot::now() - start < 4h);
}

// TEST: Nested any/all
cot::task<> test_nested_combinators() {
    auto start = cot::now();
    co_await cot::any(cot::all(cot::after(1h), cot::after(2h)), cot::after(10h));
    std::cerr << cot::now() << ": nested done\n";
    assert(cot::now() - start >= 2h && cot::now() - start < 3h);
}

// TEST: co_await a task<void>
cot::task<> inner_void() {
    co_await cot::after(1h);
    std::cerr << cot::now() << ": inner void done\n";
}
cot::task<> test_await_void() {
    auto start = cot::now();
    co_await inner_void();
    std::cerr << cot::now() << ": outer void done\n";
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
}

// TEST: Two racing tasks
cot::task<> racer(const char* name, int hours) {
    co_await cot::after(std::chrono::hours(hours));
    std::cerr << cot::now() << ": " << name << "\n";
}
cot::task<> test_racers() {
    auto start = cot::now();
    racer("A", 3).detach();
    racer("B", 2).detach();
    co_await cot::after(4h);
    std::cerr << cot::now() << ": racers done\n";
    assert(cot::now() - start >= 4h && cot::now() - start < 5h);
}

// TEST: any/all with all asap
cot::task<> test_any_all_asap() {
    auto start = cot::now();
    co_await cot::any(cot::asap(), cot::asap());
    std::cerr << "any-asap done\n";
    co_await cot::all(cot::asap(), cot::asap());
    std::cerr << "all-asap done\n";
    assert(cot::now() - start < 1h);
}

// TEST: Move-only return type
cot::task<std::unique_ptr<int>> make_ptr() {
    co_await cot::after(1h);
    co_return std::make_unique<int>(99);
}
cot::task<> test_move_only() {
    auto start = cot::now();
    auto p = co_await make_ptr();
    std::cerr << "ptr: " << *p << "\n";
    assert(*p == 99);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
}

// TEST: attempt succeeds — task completes before timeout
cot::task<int> slow_value() {
    co_await cot::after(1h);
    co_return 77;
}
cot::task<> test_attempt_success() {
    auto start = cot::now();
    auto result = co_await cot::attempt(slow_value(), cot::after(10h));
    assert(result.has_value());
    assert(*result == 77);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "attempt_success: " << *result << "\n";
}

// TEST: attempt cancelled — timeout fires before task completes
cot::task<int> very_slow_value() {
    co_await cot::after(100h);
    co_return 99;
}
cot::task<> test_attempt_cancelled() {
    auto start = cot::now();
    auto result = co_await cot::attempt(very_slow_value(), cot::after(1h));
    assert(!result.has_value());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "attempt_cancelled: nullopt\n";
}

// TEST: attempt with already-done task
cot::task<> test_attempt_already_done() {
    auto start = cot::now();
    auto result = co_await cot::attempt(immediate(), cot::after(10h));
    assert(result.has_value());
    assert(*result == 42);
    assert(cot::now() - start < 1h);
    std::cerr << "attempt_already_done: " << *result << "\n";
}

// TEST: attempt destroys task argument early
struct live_counter {
    live_counter() { ++alive; }
    ~live_counter() { --alive; }
    static unsigned long alive;
};
unsigned long live_counter::alive = 0;
cot::task<> test_attempt_early_destroy() {
    auto worker = [&]() -> cot::task<> {
        live_counter l;
        co_await cot::after(1h);
    };
    assert(live_counter::alive == 0);
    auto t = cot::attempt(worker(), cot::after(30min));
    assert(live_counter::alive == 1);
    co_await t;
    assert(live_counter::alive == 0);
    std::cerr << "attempt_early_destroy: ok\n";
}

// TEST: attempt with nested tasks — cancellation cascades
cot::task<int> nested_slow() {
    co_await cot::after(50h);
    auto v = co_await very_slow_value();
    co_return v + 1;
}
cot::task<> test_attempt_nested() {
    auto start = cot::now();
    auto result = co_await cot::attempt(nested_slow(), cot::after(1h));
    assert(!result.has_value());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "attempt_nested: nullopt\n";
}

// TEST: attempt on task<optional<T>> — succeeds, no double-wrapping
cot::task<std::optional<int>> maybe_value() {
    co_await cot::after(1h);
    co_return 55;
}
cot::task<> test_attempt_optional_success() {
    auto start = cot::now();
    auto result = co_await cot::attempt(maybe_value(), cot::after(10h));
    // result should be std::optional<int>, not std::optional<std::optional<int>>
    static_assert(std::is_same_v<decltype(result), std::optional<int>>);
    assert(result.has_value());
    assert(*result == 55);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "attempt_optional_success: " << *result << "\n";
}

// TEST: attempt on task<optional<T>> — cancelled
cot::task<> test_attempt_optional_cancelled() {
    auto start = cot::now();
    auto result = co_await cot::attempt(maybe_value(), cot::after(0h));
    static_assert(std::is_same_v<decltype(result), std::optional<int>>);
    assert(!result.has_value());
    assert(cot::now() - start < 1h);
    std::cerr << "attempt_optional_cancelled: nullopt\n";
}

// TEST: attempt on task<optional<T>> — task itself returns nullopt
cot::task<std::optional<int>> returns_nullopt() {
    co_await cot::after(1h);
    co_return std::nullopt;
}
cot::task<> test_attempt_optional_inner_nullopt() {
    auto start = cot::now();
    auto result = co_await cot::attempt(returns_nullopt(), cot::after(10h));
    static_assert(std::is_same_v<decltype(result), std::optional<int>>);
    // Task completed but returned nullopt — indistinguishable from cancellation
    assert(!result.has_value());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "attempt_optional_inner_nullopt: nullopt\n";
}

// TEST: Lazy task with co_await — task doesn't run until co_awaited
bool lazy_ran = false;
cot::task<int> lazy_task() {
    co_await cot::interest{};
    lazy_ran = true;
    co_await cot::after(1h);
    co_return 42;
}
cot::task<> test_lazy_await() {
    lazy_ran = false;
    auto start = cot::now();
    auto t = lazy_task();
    co_await cot::after(10h);  // advance virtual time; task still blocked on interest
    assert(!lazy_ran && "lazy task should not have run yet");
    auto val = co_await t;     // triggers interest
    assert(lazy_ran && "lazy task should have run");
    assert(val == 42);
    assert(cot::now() - start >= 11h && cot::now() - start < 12h);
    std::cerr << "lazy_await: " << val << "\n";
}

// TEST: Lazy task with start() and resolution()
bool lazy_comp_ran = false;
cot::task<int> lazy_comp_task() {
    co_await cot::interest{};
    lazy_comp_ran = true;
    co_await cot::after(1h);
    co_return 77;
}
cot::task<> test_lazy_completion() {
    lazy_comp_ran = false;
    auto start = cot::now();
    auto t = lazy_comp_task();
    co_await cot::after(10h);  // advance virtual time; task still blocked on interest
    assert(!lazy_comp_ran && "lazy task should not have run yet");
    t.start();
    auto ev = t.resolution();
    co_await ev;
    assert(lazy_comp_ran && "lazy task should have run after start()");
    auto val = co_await t;
    assert(val == 77);
    assert(cot::now() - start >= 11h && cot::now() - start < 12h);
    std::cerr << "lazy_completion: " << val << "\n";
}

// TEST: Lazy task with attempt — attempt triggers interest via resolution()
cot::task<int> lazy_attempt_task() {
    co_await cot::interest{};
    co_await cot::after(1h);
    co_return 55;
}
cot::task<> test_lazy_attempt() {
    auto start = cot::now();
    auto result = co_await cot::attempt(lazy_attempt_task(), cot::after(100h));
    assert(result.has_value());
    assert(*result == 55);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "lazy_attempt: " << *result << "\n";
}

// TEST: Lazy task with internal timeout — any(interest, after(...)) auto-starts
bool lazy_timeout_ran = false;
cot::steady_time_point lazy_timeout_time;
cot::task<int> lazy_timeout_task() {
    co_await cot::any(cot::interest{}, cot::after(5h));
    lazy_timeout_ran = true;
    lazy_timeout_time = cot::steady_now();
    co_await cot::after(1h);
    co_return 33;
}
cot::task<> test_lazy_internal_timeout() {
    lazy_timeout_ran = false;
    auto start = cot::steady_now();
    auto t = lazy_timeout_task();
    // Don't co_await t — let the internal timeout fire
    co_await cot::after(10h);
    assert(lazy_timeout_ran && "task should have auto-started via internal timeout");
    // Task body should have started at ~5h (from internal timeout), not 10h
    assert(lazy_timeout_time - start <= 6h && "should have started near the 5h timeout");
    auto val = co_await t;
    assert(val == 33);
    std::cerr << "lazy_internal_timeout: " << val << "\n";
}

// TEST: Non-lazy task — verify existing tasks are unaffected
bool nonlazy_ran = false;
cot::task<int> nonlazy_task() {
    nonlazy_ran = true;
    co_await cot::after(1h);
    co_return 99;
}
cot::task<> test_nonlazy() {
    nonlazy_ran = false;
    auto start = cot::now();
    auto t = nonlazy_task();
    assert(nonlazy_ran && "non-lazy task should run immediately");
    auto val = co_await t;
    assert(val == 99);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "nonlazy: " << val << "\n";
}

// TEST: Pre-started task with nested interest quorum — exercises apply_interest
//     delegation through non-f_interest quorum.
//     The task suspends on a non-interest event first, has start() called,
//     then reaches co_await all(any(interest{}, ...), after(...)).
//     apply_interest delegates to the inner any-quorum, which completes
//     immediately (interest is pre-triggered). The outer all-quorum gets
//     one trigger but needs two, so the task waits for after(3h).
cot::task<int> delayed_interest_task() {
    co_await cot::after(1h);
    co_await cot::all(
        cot::any(cot::interest{}, cot::after(100h)),
        cot::after(3h)
    );
    co_return 42;
}
cot::task<> test_delayed_interest() {
    auto start = cot::now();
    auto t = delayed_interest_task();
    // Task is suspended on after(1h)
    t.start();  // pre-trigger interest (no event yet, sets has_interest_)
    auto val = co_await t;
    assert(val == 42);
    // Should complete at 4h (1h + 3h), NOT 101h (1h + 100h)
    assert(cot::now() - start >= 4h && cot::now() - start < 5h);
    std::cerr << "delayed_interest: " << val << "\n";
}

// TEST: Pre-started task with top-level any(interest{}, ...) — the cascade
//     fully satisfies the any-quorum during apply_interest, so the event
//     is already triggered when await_suspend tries to add the coroutine.
cot::task<int> prestarted_any_task() {
    co_await cot::after(1h);
    co_await cot::any(cot::interest{}, cot::after(100h));
    co_return 42;
}
cot::task<> test_prestarted_any() {
    auto start = cot::now();
    auto t = prestarted_any_task();
    t.start();
    auto val = co_await t;
    assert(val == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "prestarted_any: " << val << "\n";
}

// TEST: Folded interest plus nested interest child — exercises the sequential
//     (non-else) path in fix_want_interest, where the quorum has both
//     f_interest (from a direct interest{} argument) and a child with
//     f_want_interest (from any(interest{}, ...)).
cot::task<int> interest_and_nested_interest() {
    co_await cot::all(cot::interest{}, cot::any(cot::interest{}, cot::after(100h)));
    co_return 42;
}
cot::task<> test_interest_and_nested() {
    auto start = cot::now();
    auto t = interest_and_nested_interest();
    auto val = co_await t;  // triggers interest
    assert(val == 42);
    // Interest satisfies both the folded interest{} and the nested
    // any(interest{}, ...), so the all-quorum completes without waiting
    // for after(100h).
    assert(cot::now() - start < 1h);
    std::cerr << "interest_and_nested: " << val << "\n";
}

// TEST: interest_event — returns event without suspending
bool ie_continued = false;
cot::task<int> interest_event_task() {
    auto e = co_await cot::interest_event{};
    ie_continued = true;  // should run immediately, no suspend
    assert(!e.triggered() && "interest event should not be triggered yet");
    co_await e;  // now actually wait for interest
    assert(e.triggered());
    co_await cot::after(1h);
    co_return 42;
}
cot::task<> test_interest_event() {
    ie_continued = false;
    auto start = cot::now();
    auto t = interest_event_task();
    assert(ie_continued && "interest_event{} should not suspend");
    co_await cot::after(10h);
    assert(!t.done() && "task should still be waiting for interest");
    auto val = co_await t;  // triggers interest
    assert(val == 42);
    assert(cot::now() - start >= 11h && cot::now() - start < 12h);
    std::cerr << "interest_event: " << val << "\n";
}

// TEST: Several coroutines on one driver wait on quorums (`any()`,
// `attempt()`) that share a member, and the driver triggers that member (a
// timer or `asap()` event). Every coroutine must wake.
cot::task<> test_shared_quorum_member() {
    // runs synchronously, before the harness's loop()
    int ran = 0;
    auto direct = [&](cot::event e) -> cot::task<> {
        co_await e;
        ++ran;
    };
    auto via_any = [&](cot::event e, cot::event other) -> cot::task<> {
        co_await cot::any(e, other);
        ++ran;
    };

    // direct listener registered before the quorum
    {
        ran = 0;
        cot::event e = cot::after(1ms), other;
        auto t1 = direct(e), t2 = via_any(e, other);
        cot::loop();
        assert(t1.done() && t2.done() && ran == 2);
    }

    // quorum registered before the direct listener
    {
        ran = 0;
        cot::event e = cot::after(1ms), other;
        auto t1 = via_any(e, other), t2 = direct(e);
        cot::loop();
        assert(t1.done() && t2.done() && ran == 2);
    }

    // two quorums, timer member
    {
        ran = 0;
        cot::event e = cot::after(1ms), other;
        auto t1 = via_any(e, other), t2 = via_any(e, other);
        cot::loop();
        assert(t1.done() && t2.done() && ran == 2);
    }

    // two quorums, asap member
    {
        ran = 0;
        cot::event e = cot::asap(), other;
        auto t1 = via_any(e, other), t2 = via_any(e, other);
        cot::loop();
        assert(t1.done() && t2.done() && ran == 2);
    }

    // control: the same shape works when user code triggers the member
    {
        ran = 0;
        cot::event e, other;
        auto t1 = via_any(e, other), t2 = via_any(e, other);
        e.trigger();
        cot::loop();
        assert(t1.done() && t2.done() && ran == 2);
    }

    // one timeout event shared by several `attempt()`s
    {
        int timeouts = 0;
        auto never = []() -> cot::task<int> {
            co_await cot::event();
            co_return 0;
        };
        auto user = [&](cot::event timeout) -> cot::task<> {
            auto r = co_await cot::attempt(never(), timeout);
            assert(!r);
            ++timeouts;
        };
        cot::event timeout = cot::after(5s);
        auto t1 = user(timeout), t2 = user(timeout), t3 = user(timeout);
        cot::loop();
        assert(t1.done() && t2.done() && t3.done() && timeouts == 3);
    }
    std::cerr << "test_shared_quorum_member: ok\n";
    co_return;
}

// TEST: Every coroutine waiting on an event runs when the event triggers,
// however many wait on it and whatever triggers it.
cot::task<> test_event_many_waiters() {
    // runs synchronously, before the harness's loop()
    std::string ran;
    auto direct = [&](char c, cot::event e) -> cot::task<> {
        co_await e;
        ran += c;
    };
    auto via_any = [&](char c, cot::event e, cot::event other) -> cot::task<> {
        co_await cot::any(e, other);
        ran += c;
    };
    // true iff waiters `a`, `b`, ... (`n` of them) each ran once, in any order
    auto all_ran = [&](int n) {
        std::string sorted = ran;
        std::sort(sorted.begin(), sorted.end());
        return sorted == std::string("abcdefgh").substr(0, n);
    };

    for (int n = 1; n <= 8; ++n) {
        // timer
        {
            ran.clear();
            cot::event e = cot::after(1ms);
            std::vector<cot::task<>> ts;
            for (int i = 0; i != n; ++i) {
                ts.push_back(direct('a' + i, e));
            }
            cot::loop();
            assert(all_ran(n));
        }
        // asap
        {
            ran.clear();
            cot::event e = cot::asap();
            std::vector<cot::task<>> ts;
            for (int i = 0; i != n; ++i) {
                ts.push_back(direct('a' + i, e));
            }
            cot::loop();
            assert(all_ran(n));
        }
        // triggered by hand, before the loop runs
        {
            ran.clear();
            cot::event e;
            std::vector<cot::task<>> ts;
            for (int i = 0; i != n; ++i) {
                ts.push_back(direct('a' + i, e));
            }
            e.trigger();
            cot::loop();
            assert(all_ran(n));
        }
        // triggered by hand, from a coroutine
        {
            ran.clear();
            cot::event e;
            std::vector<cot::task<>> ts;
            for (int i = 0; i != n; ++i) {
                ts.push_back(direct('a' + i, e));
            }
            auto trigger_later = [&]() -> cot::task<> {
                co_await cot::after(1ms);
                e.trigger();
            };
            auto tt = trigger_later();
            cot::loop();
            assert(all_ran(n) && tt.done());
        }
        // timer, with every other waiter behind a quorum
        {
            ran.clear();
            cot::event e = cot::after(1ms), other;
            std::vector<cot::task<>> ts;
            for (int i = 0; i != n; ++i) {
                ts.push_back(i % 2 ? via_any('a' + i, e, other) : direct('a' + i, e));
            }
            cot::loop();
            assert(all_ran(n));
        }
    }

    // The first waiter to run may destroy the others before they run.
    for (int quorum = 0; quorum != 2; ++quorum) {
        ran.clear();
        cot::event e = cot::after(1ms), other;
        std::vector<cot::task<>> victims;
        auto killer = [&](cot::event e) -> cot::task<> {
            co_await e;
            ran += 'k';
            victims.clear();
        };
        auto kt = killer(e);
        for (int i = 0; i != 4; ++i) {
            victims.push_back(quorum ? via_any('a' + i, e, other) : direct('a' + i, e));
        }
        cot::loop();
        // the killer need not run first, but once it has run no victim does
        assert(kt.done() && ran.back() == 'k');
    }
    std::cerr << "test_event_many_waiters: ok\n";
    co_return;
}

// TEST: When events trigger at the same logical time, the coroutines waiting
// on the earlier-registered event run first, whether they wait on it
// directly or through a quorum.
cot::task<> test_same_time_order() {
    // runs synchronously, before the harness's loop()
    std::string ran;
    auto direct = [&](char c, cot::event e) -> cot::task<> {
        co_await e;
        ran += c;
    };
    auto via_any = [&](char c, cot::event e, cot::event other) -> cot::task<> {
        co_await cot::any(e, other);
        ran += c;
    };
    // true iff `ran[first, first + n)` holds the `n` letters starting at `c`,
    // in any order
    auto group = [&](size_t first, size_t n, char c) {
        std::string part = ran.substr(first, n), want;
        std::sort(part.begin(), part.end());
        for (size_t i = 0; i != n; ++i) {
            want += char(c + i);
        }
        return part == want;
    };

    for (int asap = 0; asap != 2; ++asap) {
        auto make = [&]() { return asap ? cot::asap() : cot::after(1ms); };

        // two quorum waiters on the first event, a direct waiter on the second
        {
            ran.clear();
            cot::event e1 = make(), e2 = make(), other;
            auto a = via_any('a', e1, other), b = via_any('b', e1, other),
                c = direct('c', e2);
            cot::loop();
            assert(ran.size() == 3 && group(0, 2, 'a') && ran[2] == 'c');
        }

        // three events, each with direct and quorum waiters
        {
            ran.clear();
            cot::event e1 = make(), e2 = make(), e3 = make(), other;
            auto a = direct('a', e1), b = via_any('b', e1, other),
                c = via_any('c', e1, other);
            auto d = via_any('d', e2, other), e = direct('e', e2),
                f = direct('f', e2), g = via_any('g', e2, other);
            auto h = via_any('h', e3, other), i = via_any('i', e3, other);
            cot::loop();
            assert(ran.size() == 9 && group(0, 3, 'a') && group(3, 4, 'd')
                   && group(7, 2, 'h'));
        }
    }
    std::cerr << "test_same_time_order: ok\n";
    co_return;
}

// TEST: explicit_trigger_quorum — test difference between natural and explicit
// trigger on a quorum event
cot::task<> test_explicit_trigger_quorum() {
    // Natural case: quorum completes because one member fires
    {
        auto slow = cot::after(100h);
        auto q = cot::any(cot::after(1h), slow);
        // slow has the quorum as a listener
        assert(!slow.idle());
        co_await q;  // after(1h) fires → complete_quorum deregisters from slow
        assert(slow.idle() && "natural: slow should have no listeners after quorum completes");
    }

    // Explicit trigger case: quorum triggered directly
    {
        auto slow = cot::after(100h);
        auto q = cot::any(cot::after(100h), slow);
        // slow has the quorum as a listener
        assert(!slow.idle());
        q.trigger();  // trigger quorum explicitly
        co_await q;   // resumes immediately (already triggered)
        // members_ not cleared → slow still has quorum as listener
        assert(slow.idle() && "explicit: slow should have no listeners after quorum completes");
    }
    std::cerr << "explicit_trigger_quorum: ok\n";
}

// TEST: multi_interest — all(interest{}, interest{}) should count both
cot::task<int> multi_interest_task() {
    co_await cot::all(cot::interest{}, cot::interest{});
    co_return 42;
}
cot::task<> test_multi_interest() {
    auto start = cot::now();
    auto t = multi_interest_task();
    auto val = co_await t;  // triggers interest, satisfying both interest{} members
    assert(val == 42);
    assert(cot::now() - start < 1h);
    std::cerr << "multi_interest: " << val << "\n";
}

// TEST: Nested interest propagation through any()
//     In fix_want_interest, if processing local interest{} satisfies the quorum
//     (as it does for any()), we trigger and return WITHOUT propagating interest
//     to child quorums. This is the lazy semantics: interest propagates only
//     when someone actually co_awaits the child event, not eagerly through the
//     quorum chain. This test verifies that behavior.
cot::task<int> nip_task() {
    co_await cot::interest{};   // suspend until someone co_awaits us
    // Now our interest event IS triggered.

    // inner: would resolve immediately if interest were propagated
    auto inner = cot::any(cot::interest{}, cot::after(100h));

    // Outer: any(interest{}, inner). Our interest is already triggered,
    // so fix_want_interest's interest{} satisfies the any immediately
    // without propagating interest to inner.
    co_await cot::any(cot::interest{}, inner);

    // inner was NOT triggered (interest not propagated).
    assert(!inner.triggered());

    // But a re-await resolves inner immediately: fix_want_interest fires
    // with our (still-triggered) interest event.
    co_await inner;
    assert(inner.triggered());

    co_return 42;
}
cot::task<> test_nested_interest_propagation() {
    auto start = cot::now();
    auto t = nip_task();
    auto val = co_await t;
    assert(val == 42);
    assert(cot::now() - start < 1h);
    std::cerr << "nested_interest_propagation: " << val << "\n";
}

// TEST: Stored event triggers without listeners — tests that the timer heap
//     does not garbage-collect an event just because nobody is co_awaiting it.
//     Create an event via after(200ms), store it in a variable (but don't
//     co_await it), then wait 400ms. The stored event should have triggered.
cot::task<> test_stored_event_triggers() {
    auto start = cot::now();
    auto e = cot::after(200ms);
    assert(!e.triggered() && "event should not be triggered immediately");
    co_await cot::after(400ms);
    assert(e.triggered() && "stored event should have triggered after 400ms");
    assert(cot::now() - start >= 400ms && cot::now() - start < 500ms);
    std::cerr << "stored_event_triggers: ok\n";
}

// TEST: Timer heap autocull — verifies that the timer heap stays small through
//     the amortized empty() check within timer_heap::emplace
cot::task<> test_timer_heap_cull() {
    std::vector<cot::event> events;
    for (int i = 0; i < 100; ++i) {
        events.push_back(cot::any(cot::after(10ms), cot::after(300ms)));
    }
    // 200 timer entries created (100 x 10ms + 100 x 300ms), plus our own.
    // After the 10ms timers fire, the any() quorums deregister from the 300ms
    // timers, making those 100 entries stale (empty).
    co_await cot::after(100ms);
    // Each after() call does a timer_heap::emplace, which probes a random entry
    // and culls it if empty (autocull). With ~100 stale entries and no other
    // entries, the first emplace should cull down to ~32 (the autocull loop
    // threshold).
    co_await cot::after(1ms);
    size_t sz = cot::driver::current->timer_size();
    std::cerr << "timer_heap_cull: timer_size=" << sz << "\n";
    assert(sz < 80 && "timer heap should have autoculled stale 300ms entries");
}

// TEST: any(event()) should not be immediately triggered.
//     A default-constructed event is untriggered, and any() of an untriggered
//     event should remain untriggered. Test both the single-argument path
//     (make_event passthrough) and the multi-argument quorum path.
cot::task<> test_any_default_event() {
    auto e1 = cot::any(cot::event());
    assert(!e1.triggered() && "any(event()) should not be immediately triggered");
    auto e2 = cot::any(cot::event(), cot::event());
    assert(!e2.triggered() && "any(event(), event()) should not be immediately triggered");
    std::cerr << "any_default_event: ok\n";
    co_return;
}

// TEST: Duplicate event in quorum — the same event added to a quorum multiple
//     times. When it triggers, trigger_member is called once per listener entry,
//     and the quorum must handle the duplicate removals without double-free.
cot::task<> test_duplicate_event_in_quorum() {
    // Case 1: any(e, e, e2) — e triggers, quorum fires on first trigger_member,
    // second trigger_member must safely remove the remaining duplicate.
    {
        auto e = cot::event();
        auto e2 = cot::event();
        auto q = cot::any(e, e, e2);
        assert(!q.triggered());
        e.trigger();
        assert(q.triggered() && "any(e,e,e2) should trigger when e triggers");
    }

    // Case 2: the user's exact scenario — nested in all()
    {
        auto e = cot::event();
        auto e2 = cot::event();
        auto q = cot::all(cot::any(e, e, e2), cot::after(200ms));
        assert(!q.triggered());
        e.trigger();
        // any() is satisfied but all() still needs after(200ms)
        assert(!q.triggered() && "all() should not trigger yet");
        co_await q;
        assert(q.triggered());
    }

    // Case 3: all(e, e) — same event twice in an all-quorum.
    // Triggering e once should count for both copies.
    {
        auto e = cot::event();
        auto q = cot::all(e, e);
        assert(!q.triggered());
        e.trigger();
        assert(q.triggered() && "all(e,e) should trigger when e triggers");
    }

    // Case 4: any(e, e) — dropped without triggering.
    // Tests the destroy/cull path with duplicate untriggered members.
    {
        auto e = cot::event();
        auto q = cot::any(e, e);
        assert(!q.triggered());
        // q goes out of scope → destroy() → cull_members() with duplicates
    }

    // Case 5: any(e, e) with explicit trigger on e
    {
        auto e = cot::event();
        auto q = cot::any(e, e);
        e.trigger();
        assert(q.triggered());
        co_await q; // should resume immediately
    }

    // Case 6: three copies in any(), nested in all() with another any()
    {
        auto e = cot::event();
        auto e2 = cot::event();
        auto q = cot::all(cot::any(e, e, e), cot::any(e2, e2));
        assert(!q.triggered());
        e.trigger();
        assert(!q.triggered() && "need e2 too for all()");
        e2.trigger();
        assert(q.triggered());
    }

    std::cerr << "duplicate_event_in_quorum: ok\n";
    co_return;
}

// TEST: keepalive — loop stays alive until keepalive event triggers
cot::task<> test_keepalive() {
    auto done = cot::event();
    cot::keepalive(done);
    bool detached_ran = false;

    auto worker = [&]() -> cot::task<> {
        co_await cot::after(5h);
        detached_ran = true;
        done.trigger();
    };
    worker().detach();

    co_await done;
    assert(detached_ran && "keepalive should have kept loop alive for detached task");
    std::cerr << "keepalive: ok\n";
}

// TEST: keepalive with already-triggered event — no effect on loop
cot::task<> test_keepalive_triggered() {
    auto e = cot::event();
    e.trigger();
    cot::keepalive(e);
    std::cerr << "keepalive_triggered: ok\n";
    co_return;
}

// TEST: Mutex: exclusive/shared ordering
cot::task<> test_mutex_exclusive(cot::mutex& m, std::vector<int>& ops, int id) {
    cot::unique_lock guard(co_await m.lock());
    ops.push_back(id);
    co_await cot::after(1s);
    ops.push_back(-id);
}
cot::task<> test_mutex_shared(cot::mutex& m, std::vector<int>& ops, int id) {
    cot::shared_lock guard(co_await m.lock_shared());
    ops.push_back(id);
    co_await cot::after(1s);
    ops.push_back(-id);
}
cot::task<> test_mutex() {
    cot::mutex m;
    std::vector<int> ops;
    test_mutex_exclusive(m, ops, 1).detach();
    test_mutex_shared(m, ops, 2).detach();
    test_mutex_shared(m, ops, 3).detach();
    test_mutex_exclusive(m, ops, 4).detach();
    test_mutex_shared(m, ops, 5).detach();
    co_await cot::after(100s);
    std::vector<int> expected = {1, -1, 2, 3, -2, -3, 4, -4, 5, -5};
    //std::print(std::cerr, "order {}\n", ops);
    assert(ops == expected && "mutex ordering mismatch");
    std::cerr << "mutex: ok\n";
}

// TEST: Mutex cancellation: a lock guard's lock attempt that loses a race
//     with a timeout leaves the mutex's queue, and the mutex still works for
//     subsequent waiters.
cot::task<> test_mutex_cancellation() {
    cot::mutex m;
    std::vector<int> ops;

    // Task 1: hold exclusive lock for 2s
    auto task1 = [&]() -> cot::task<> {
        cot::unique_lock guard(co_await m.lock());
        ops.push_back(1);
        co_await cot::after(2s);
        ops.push_back(-1);
    };
    task1().detach();

    // Task 2: try to get shared lock, but give up after 1s. Its request
    // should leave the queue, not obtain the lock.
    auto task2 = [&]() -> cot::task<> {
        cot::shared_lock guard(m, std::defer_lock);
        co_await cot::first(guard.lock(), cot::after(1s));
        assert(!guard.owns_lock() && "lock_shared should not have succeeded");
        ops.push_back(20);
    };
    task2().detach();

    // Task 3: exclusive lock, enqueues behind the (soon-to-be-cancelled) task 2
    auto task3 = [&]() -> cot::task<> {
        cot::unique_lock guard(co_await m.lock());
        ops.push_back(3);
        co_await cot::after(1s);
        ops.push_back(-3);
    };
    task3().detach();

    // Task 4: shared lock, enqueues behind task 3
    auto task4 = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(4);
        co_await cot::after(1s);
        ops.push_back(-4);
    };
    task4().detach();

    co_await cot::after(100s);
    std::cerr << "task 0\n";

    // t=0:  task1 acquires exclusive lock, pushes 1
    // t=0:  tasks 2,3,4 enqueue as waiters: [shared(2), excl(3), shared(4)]
    // t=1s: task2's attempt times out and its request leaves the queue;
    //       task2 pushes 20
    // t=2s: task1 pushes -1, unlocks; notify() triggers excl(3); task3
    //       pushes 3
    // t=3s: task3 pushes -3, unlocks; notify() triggers shared(4); task4 pushes 4
    // t=4s: task4 pushes -4, unlocks
    std::cerr << "mutex_cancellation ops:";
    for (int op : ops) {
        std::cerr << ' ' << op;
    }
    std::cerr << '\n';
    std::vector<int> expected = {1, 20, -1, 3, -3, 4, -4};
    assert(ops == expected && "mutex cancellation ordering mismatch");
    std::cerr << "mutex_cancellation: ok\n";
}

// TEST: Mutex cancellation with shared holder: T1 holds shared, T2 wants
//     exclusive (cancelled), T3 wants shared. After T2 is cancelled and T1
//     unlocks, T3 should be unblocked. Also tests a variant with two shared
//     holders (T1a, T1b), where the first unlock_shared does NOT call
//     notify_locked() (an exclusive request is next and another shared lock
//     remains), but the second does.
cot::task<> test_mutex_cancel_excl_waiter() {
    cot::mutex m;
    std::vector<int> ops;

    // T1: hold shared for 2s
    auto t1 = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(1);
        co_await cot::after(2s);
        ops.push_back(-1);
    };
    t1().detach();

    // T2: want exclusive, cancel after 1s
    auto t2 = [&]() -> cot::task<> {
        cot::unique_lock guard(m, std::defer_lock);
        co_await cot::first(guard.lock(), cot::after(1s));
        ops.push_back(20);
        // The guard is left alone, so the abandoned request stays queued
        // until the mutex next looks at it.
        co_await cot::after(10s);
        assert(!guard.owns_lock() && "exclusive lock should not have succeeded");
    };
    t2().detach();

    // T3: want shared, enqueues behind T2
    auto t3 = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(3);
        co_await cot::after(1s);
        ops.push_back(-3);
    };
    t3().detach();

    co_await cot::after(100s);

    // t=0:  T1 acquires shared, pushes 1. T2 enqueues exclusive. T3 enqueues shared.
    // t=1s: T2 times out, pushes 20; its abandoned request is still queued.
    // t=2s: T1 pushes -1, unlocks shared. notify() pops T2's request, triggers T3.
    //       T3 pushes 3.
    // t=3s: T3 pushes -3, unlocks.
    //std::print(std::cerr, "cancel_excl_waiter ops: {}\n", ops);
    std::vector<int> expected = {1, 20, -1, 3, -3};
    assert(ops == expected && "cancel_excl_waiter ordering mismatch");
    std::cerr << "cancel_excl_waiter: ok\n";
}

// TEST: Same scenario but with two shared holders. The first unlock_shared
//     skips notify_locked() (mf_next_excl is set and another shared lock
//     remains). The second unlock_shared calls it and unblocks T3.
cot::task<> test_mutex_cancel_excl_waiter_2shared() {
    cot::mutex m;
    std::vector<int> ops;

    // T1a: hold shared for 2s
    auto t1a = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(1);
        co_await cot::after(2s);
        ops.push_back(-1);
    };
    t1a().detach();

    // T1b: hold shared for 3s
    auto t1b = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(2);
        co_await cot::after(3s);
        ops.push_back(-2);
    };
    t1b().detach();

    // T2: want exclusive, cancel after 1s
    auto t2 = [&]() -> cot::task<> {
        cot::unique_lock guard(m, std::defer_lock);
        co_await cot::first(guard.lock(), cot::after(1s));
        ops.push_back(20);
        // The guard is left alone, so the abandoned request stays queued
        // until the mutex next looks at it.
        co_await cot::after(10s);
        assert(!guard.owns_lock() && "exclusive lock should not have succeeded");
    };
    t2().detach();

    // T3: want shared, enqueues behind T2
    auto t3 = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(3);
        co_await cot::after(1s);
        ops.push_back(-3);
    };
    t3().detach();

    co_await cot::after(100s);

    // t=0:  T1a,T1b acquire shared (push 1,2). T2 enqueues excl. T3 enqueues shared.
    // t=1s: T2 times out, pushes 20; its abandoned request is still queued.
    // t=2s: T1a pushes -1, unlocks. unlock_shared does NOT notify (two shared
    //       locks were held, and mf_next_excl is set).
    // t=3s: T1b pushes -2, unlocks. notify() pops T2's request, triggers T3. T3 pushes 3.
    // t=4s: T3 pushes -3.
    //std::print(std::cerr, "cancel_excl_waiter_2shared ops: {}\n", ops);
    std::vector<int> expected = {1, 2, 20, -1, -2, 3, -3};
    assert(ops == expected && "cancel_excl_waiter_2shared ordering mismatch");
    std::cerr << "cancel_excl_waiter_2shared: ok\n";
}

// TEST: unique_lock: RAII, construction from `co_await lock()`, move, unlock, release
cot::task<> test_unique_lock() {
    cot::mutex m;
    std::vector<int> ops;

    // Construction from co_await lock()
    auto task1 = [&]() -> cot::task<> {
        cot::unique_lock ul(co_await m.lock());
        assert(ul.owns_lock());
        assert(ul.mutex() == &m);
        assert(static_cast<bool>(ul));
        ops.push_back(1);
        co_await cot::after(1s);
        ops.push_back(-1);
        // RAII unlock on scope exit
    };
    task1().detach();

    // defer_lock + explicit lock()
    auto task2 = [&]() -> cot::task<> {
        cot::unique_lock ul(m, std::defer_lock);
        assert(!ul.owns_lock());
        assert(ul.mutex() == &m);
        co_await ul.lock();
        assert(ul.owns_lock());
        ops.push_back(2);
        co_await cot::after(1s);
        ops.push_back(-2);
        // RAII unlock
    };
    task2().detach();

    // try_to_lock (should fail while held)
    auto task3 = [&]() -> cot::task<> {
        co_await cot::asap(); // let task1 acquire first
        cot::unique_lock ul(m, std::try_to_lock);
        assert(!ul.owns_lock());
        ops.push_back(30); // 30 = failed try_lock
        // wait for task1 to release, then task2 to acquire and release
        co_await cot::after(10s);
        // now mutex is free, try again via method
        assert(ul.try_lock());
        assert(ul.owns_lock());
        ops.push_back(3);
        ul.unlock();
        assert(!ul.owns_lock());
        ops.push_back(-3);
    };
    task3().detach();

    co_await cot::after(100s);
    std::vector<int> expected = {1, 30, -1, 2, -2, 3, -3};
    assert(ops == expected && "unique_lock ordering mismatch");
    std::cerr << "unique_lock: ok\n";
}

// TEST: moving a unique_lock or shared_lock while its lock request is pending
// transfers the request; the grant goes to the moved-to lock
cot::task<> test_lock_moved_while_pending() {
    cot::mutex m;
    {
        cot::unique_lock holder(co_await m.lock());
        cot::unique_lock g(m, std::defer_lock);
        auto req = g.lock();            // pending: `holder` has the mutex
        assert(!g.owns_lock());
        cot::unique_lock g2(std::move(g));
        holder.unlock();                // grants the request
        (void) co_await std::move(req);
        assert(g2.owns_lock() && !g.owns_lock());
    }
    assert(m.try_lock());               // g2 released it
    m.unlock();
    {
        cot::unique_lock holder(co_await m.lock());
        cot::shared_lock s(m, std::defer_lock);
        auto req = s.lock();
        cot::shared_lock s2;
        s2 = std::move(s);
        holder.unlock();
        (void) co_await std::move(req);
        assert(s2.owns_lock() && !s.owns_lock());
    }
    assert(m.try_lock());
    m.unlock();
    {
        // released while pending: nothing is granted, nothing leaks
        cot::unique_lock holder(co_await m.lock());
        cot::unique_lock g(m, std::defer_lock);
        (void) g.lock();
        assert(g.release() == &m);
        holder.unlock();
        co_await cot::asap();
        assert(m.try_lock());
        m.unlock();
    }
    std::cerr << "lock_moved_while_pending: ok\n";
}

// TEST: unique_lock: move semantics and release()
cot::task<> test_unique_lock_move() {
    cot::mutex m;

    // Move constructor transfers ownership
    cot::unique_lock ul1(co_await m.lock());
    assert(ul1.owns_lock());
    cot::unique_lock ul2(std::move(ul1));
    assert(!ul1.owns_lock());
    assert(ul1.mutex() == nullptr);
    assert(ul2.owns_lock());
    assert(ul2.mutex() == &m);

    // release() returns mutex without unlocking
    auto* released = ul2.release();
    assert(released == &m);
    assert(!ul2.owns_lock());
    assert(ul2.mutex() == nullptr);
    // Must manually unlock since we released
    m.unlock();

    // Move assignment unlocks the target
    cot::unique_lock ul3(co_await m.lock());
    cot::unique_lock ul4(m, std::defer_lock);
    ul4 = std::move(ul3); // ul4 wasn't owned, so no unlock needed
    assert(ul4.owns_lock());
    assert(!ul3.owns_lock());
    ul4.unlock();

    // adopt_lock takes over a lock held without a guard
    (co_await m.lock()).release();
    assert(!m.try_lock());
    {
        cot::unique_lock ul5(m, std::adopt_lock);
        assert(ul5.owns_lock());
        // destructor unlocks
    }

    // swap
    cot::unique_lock a(co_await m.lock());
    cot::unique_lock b(m, std::defer_lock);
    assert(a.owns_lock() && !b.owns_lock());
    a.swap(b);
    assert(!a.owns_lock() && b.owns_lock());
    assert(a.mutex() == &m && b.mutex() == &m);
    // b destructor unlocks

    std::cerr << "unique_lock_move: ok\n";
}

// TEST: shared_lock: RAII, construction from `co_await lock_shared()`, shared semantics
cot::task<> test_shared_lock() {
    cot::mutex m;
    std::vector<int> ops;

    // Two shared locks can coexist
    auto shared_holder = [&](int id) -> cot::task<> {
        cot::shared_lock sl(co_await m.lock_shared());
        assert(sl.owns_lock());
        assert(sl.mutex() == &m);
        ops.push_back(id);
        co_await cot::after(1s);
        ops.push_back(-id);
        // RAII unlock_shared
    };
    shared_holder(1).detach();
    shared_holder(2).detach();

    // Exclusive lock waits for both shared locks
    auto excl_holder = [&]() -> cot::task<> {
        cot::unique_lock ul(co_await m.lock());
        ops.push_back(3);
        co_await cot::after(1s);
        ops.push_back(-3);
    };
    excl_holder().detach();

    // defer_lock + lock() on shared_lock
    auto deferred = [&]() -> cot::task<> {
        cot::shared_lock sl(m, std::defer_lock);
        assert(!sl.owns_lock());
        co_await sl.lock();
        assert(sl.owns_lock());
        ops.push_back(4);
        co_await cot::after(1s);
        ops.push_back(-4);
    };
    deferred().detach();

    co_await cot::after(100s);
    // t=0: shared 1 and 2 acquired concurrently
    // t=1s: both release, exclusive 3 acquires
    // t=2s: 3 releases, shared 4 acquires
    // t=3s: 4 releases
    std::vector<int> expected = {1, 2, -1, -2, 3, -3, 4, -4};
    assert(ops == expected && "shared_lock ordering mismatch");
    std::cerr << "shared_lock: ok\n";
}

// TEST: shared_lock: move, try_lock, release, swap
cot::task<> test_shared_lock_move() {
    cot::mutex m;

    // Construction from co_await lock_shared(), then move
    cot::shared_lock sl1(co_await m.lock_shared());
    assert(sl1.owns_lock());
    cot::shared_lock sl2(std::move(sl1));
    assert(!sl1.owns_lock());
    assert(sl2.owns_lock());

    // release
    auto* released = sl2.release();
    assert(released == &m);
    assert(!sl2.owns_lock());
    m.unlock_shared();

    // try_to_lock when free
    {
        cot::shared_lock sl3(m, std::try_to_lock);
        assert(sl3.owns_lock());
    }

    // try_to_lock when exclusively held
    {
        cot::unique_lock holder(co_await m.lock());
        cot::shared_lock sl4(m, std::try_to_lock);
        assert(!sl4.owns_lock());
    }

    // adopt_lock takes over a lock held without a guard
    (co_await m.lock_shared()).release();
    assert(!m.try_lock());
    {
        cot::shared_lock sl5(m, std::adopt_lock);
        assert(sl5.owns_lock());
    }

    // swap
    cot::shared_lock a(co_await m.lock_shared());
    cot::shared_lock b(m, std::defer_lock);
    assert(a.owns_lock() && !b.owns_lock());
    a.swap(b);
    assert(!a.owns_lock() && b.owns_lock());

    std::cerr << "shared_lock_move: ok\n";
}

// TEST: unique_lock/shared_lock: error conditions
cot::task<> test_lock_errors() {
    cot::mutex m;
    bool caught;

    // unlock without owning
    caught = false;
    try {
        cot::unique_lock ul(m, std::defer_lock);
        ul.unlock();
    } catch (const std::system_error& e) {
        caught = true;
        assert(e.code() == std::errc::operation_not_permitted);
    }
    assert(caught && "unlock on unowned unique_lock should throw");

    // lock when already owned
    caught = false;
    try {
        cot::unique_lock ul(co_await m.lock());
        co_await ul.lock();
    } catch (const std::system_error& e) {
        caught = true;
        assert(e.code() == std::errc::resource_deadlock_would_occur);
    }
    assert(caught && "double lock on unique_lock should throw");
    // The lock was acquired but the coroutine threw, so ul's destructor ran...
    // Actually, the exception propagates out of lock() which is a coroutine,
    // so we need to handle this differently. Let me just test the simpler cases.

    // shared_lock: unlock without owning
    caught = false;
    try {
        cot::shared_lock sl(m, std::defer_lock);
        sl.unlock();
    } catch (const std::system_error& e) {
        caught = true;
        assert(e.code() == std::errc::operation_not_permitted);
    }
    assert(caught && "unlock on unowned shared_lock should throw");

    // try_lock on nullptr mutex
    caught = false;
    try {
        cot::unique_lock ul;
        (void) ul.try_lock();
    } catch (const std::system_error& e) {
        caught = true;
        assert(e.code() == std::errc::operation_not_permitted);
    }
    assert(caught && "try_lock on null mutex should throw");

    // shared try_lock on nullptr mutex
    caught = false;
    try {
        cot::shared_lock sl;
        (void) sl.try_lock();
    } catch (const std::system_error& e) {
        caught = true;
        assert(e.code() == std::errc::operation_not_permitted);
    }
    assert(caught && "shared try_lock on null mutex should throw");

    std::cerr << "lock_errors: ok\n";
}

// TEST: lock guards with any/all. The event returned by a guard's `lock()`
//     can be combined with other events. The guard owns the mutex once the
//     request is granted; the request stays in line as long as some copy of
//     its event is alive.
cot::task<> test_lock_guard_combinators() {
    cot::mutex m;

    // `any`: an uncontended lock completes at once
    {
        cot::unique_lock g(m, std::defer_lock);
        co_await cot::any(g.lock(), cot::after(10s));
        assert(g.owns_lock());
    }
    assert(m.try_lock());
    m.unlock();

    // the same with a shared guard
    {
        cot::shared_lock g(m, std::defer_lock);
        co_await cot::any(g.lock(), cot::after(10s));
        assert(g.owns_lock());
    }

    // `all`: both a mutex lock and a timer must complete
    {
        cot::unique_lock g(m, std::defer_lock);
        co_await cot::all(g.lock(), cot::after(1s));
        assert(g.owns_lock());
    }

    // contended: `any` races the lock against a timeout, and the lock wins
    {
        cot::unique_lock holder(co_await m.lock());
        cot::shared_lock g(m, std::defer_lock);
        auto winner = cot::any(g.lock(), cot::after(1s));
        assert(!g.owns_lock());
        // Unlock after 500ms so the lock wins
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(500ms);
            holder.unlock();
        };
        unlocker().detach();
        co_await winner;
        assert(g.owns_lock());
    }

    // contended: the timeout wins, and the request leaves the line
    {
        cot::unique_lock holder(co_await m.lock());
        cot::shared_lock g(m, std::defer_lock);
        auto winner = cot::any(g.lock(), cot::after(1s));
        // Unlock after 2s so the timeout wins
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(2s);
            holder.unlock();
        };
        unlocker().detach();
        co_await winner;
        assert(!g.owns_lock());
        co_await cot::after(2s);
        assert(!g.owns_lock());
    }
    assert(m.try_lock());
    m.unlock();

    // contended: the timeout wins, but a copy of the event survives, so the
    // request stays in line and is granted later
    {
        cot::unique_lock holder(co_await m.lock());
        cot::shared_lock g(m, std::defer_lock);
        cot::event req = g.lock();
        auto winner = cot::any(req, cot::after(1s));
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(2s);
            holder.unlock();
        };
        unlocker().detach();
        co_await winner;
        assert(!req.triggered() && !g.owns_lock());
        co_await cot::after(2s);
        assert(req.triggered() && g.owns_lock());
    }
    assert(m.try_lock());
    m.unlock();

    std::cerr << "lock_guard_combinators: ok\n";
}

// TEST: race between event trigger and mutex unlock during cot::first.
// In `co_await cot::first(ev, guard.lock())`, `ev` triggers in the same tick
// in which another coroutine unlocks the mutex, and that unlock grants the
// guard's request. `cot::first` reports `ev` as the winner, but the grant
// must not be lost: the guard owns the mutex and unlocks it when destroyed.
// (When `guard.lock()` was a coroutine that recorded ownership on resumption,
// `cot::first` destroyed it before it ran, and the mutex stayed locked.)
//
// Trigger order in this test: `ev.trigger()` first, then the unlock via
// h's destructor, so cot::first wakes with `ev` as its winner.
cot::task<> test_unique_lock_first_race() {
    cot::mutex m;
    cot::event ev;

    auto holder = [&]() -> cot::task<> {
        cot::unique_lock h(co_await m.lock());
        co_await cot::after(1h);
        ev.trigger();           // queues cot::first via the quorum
        // h goes out of scope here: ~unique_lock -> m.unlock() ->
        // notify_locked grants the lock to guard.lock()'s waiter
        // (latch incremented) and queues that coroutine in asap_.
    };

    auto racer = [&]() -> cot::task<> {
        cot::unique_lock guard(m, std::defer_lock);
        auto x = co_await cot::first(ev, guard.lock());
        int winner_index = static_cast<int>(x.index());
        // This should *always* be true, regardless of which won
        assert(winner_index == 0 || guard.owns_lock());
        // In this test, though, the `ev` should have won
        assert(winner_index == 0);
    };

    auto ht = holder();
    auto rt = racer();
    co_await ht;
    co_await rt;

    // The mutex should be unlocked because it was only locked by guards. Bug:
    // the mutex granted the lock, but the guard was never made aware of its
    // ownership.
    assert(m.try_lock());

    std::cerr << "test_unique_lock_first_race: "
              << (soft_assert_failed ? "FAIL (mutex leaked)" : "ok") << "\n";
}

// TEST: a coroutine that is waiting for a mutex, or that has been granted
// the mutex but has not resumed yet, can be destroyed without leaving the
// mutex locked
cot::task<> test_mutex_waiter_destroyed() {
    cot::mutex m;
    auto unlocked = [&] {
        bool ok = m.try_lock();
        if (ok) {
            m.unlock();
        }
        return ok;
    };
    auto waiter = [&]() -> cot::task<> {
        cot::unique_lock guard(co_await m.lock());
        co_await cot::after(1s);
    };
    auto shared_waiter = [&]() -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        co_await cot::after(1s);
    };
    // waits for the mutex with a timeout; true if it got the mutex
    auto timed_waiter = [&](cot::duration timeout) -> cot::task<bool> {
        cot::unique_lock guard(m, std::defer_lock);
        co_await cot::first(guard.lock(), cot::after(timeout));
        co_return guard.owns_lock();
    };
    auto timed_shared_waiter = [&](cot::duration timeout) -> cot::task<bool> {
        cot::shared_lock guard(m, std::defer_lock);
        co_await cot::first(guard.lock(), cot::after(timeout));
        co_return guard.owns_lock();
    };

    // The driver is cleared while one coroutine holds the mutex and another
    // waits for it. Clearing unwinds the holder, which grants the mutex to
    // the waiter, which is unwound in turn. (Runs synchronously, before the
    // harness's loop().)
    waiter().detach();
    waiter().detach();
    cot::clear();
    cot::loop();
    assert(unlocked());

    // destroyed between the grant and its resumption
    assert(m.try_lock());
    {
        auto t = waiter();              // queued behind our lock
        m.unlock();                     // grants the mutex to `t`...
    }                                   // ...which is destroyed before it runs
    assert(unlocked());
    assert(m.try_lock());
    {
        auto t = shared_waiter();
        m.unlock();
    }
    assert(unlocked());

    // destroyed before the grant: its request is skipped
    assert(m.try_lock());
    {
        auto t = waiter();
    }
    {
        auto t = waiter();
        m.unlock();
        co_await t;
    }
    assert(unlocked());

    // loses an `attempt()` in the tick in which it is granted the mutex
    {
        cot::event ev;
        auto holder = [&]() -> cot::task<> {
            cot::unique_lock h(co_await m.lock());
            co_await cot::after(1s);
            ev.trigger();               // wakes `attempt` first...
        };                              // ...then `h` unlocks, granting `waiter`
        auto ht = holder();
        auto r = co_await cot::attempt(waiter(), ev);
        assert(!r && ht.done());
        assert(unlocked());
    }

    // a waiter with a timeout is destroyed after the grant, before it runs
    assert(m.try_lock());
    {
        auto t = timed_waiter(10s);
        m.unlock();
    }
    assert(unlocked());
    assert(m.try_lock());
    {
        auto t = timed_shared_waiter(10s);
        m.unlock();
    }
    assert(unlocked());

    // a waiter that timed out gave up its request, even if the task is
    // still around when the mutex is next unlocked
    assert(m.try_lock());
    {
        auto t = timed_waiter(1s);
        bool r = co_await t;
        assert(!r);
        m.unlock();
        assert(unlocked());
    }

    std::cerr << "mutex_waiter_destroyed: ok\n";
}

// TEST: dropping every copy of the event returned by a lock guard's `lock()`
// drops the lock attempt, so an attempt that lost a race with a timeout is
// out of line and the guard can ask again.
cot::task<> test_lock_guard_timeout() {
    cot::mutex m;
    auto waiter = [&](bool& got, cot::event done) -> cot::task<> {
        cot::unique_lock g(co_await m.lock());
        got = true;
        co_await done;
    };
    auto deadlock = [](auto f) {
        try {
            f();
        } catch (const std::system_error& e) {
            return e.code() == std::errc::resource_deadlock_would_occur;
        }
        return false;
    };

    // a request that timed out does not get the mutex; the next waiter does
    bool locked = m.try_lock();
    assert(locked);
    cot::unique_lock guard(m, std::defer_lock);
    auto x = co_await cot::first(guard.lock(), cot::after(1s));
    assert(x.index() == 1 && !guard.owns_lock());
    bool got = false;
    cot::event done;
    auto wt = waiter(got, done);
    m.unlock();
    co_await cot::asap();
    assert(got && !guard.owns_lock());

    // the guard can ask again; while that attempt is outstanding, asking
    // once more is an error
    {
        auto me = guard.lock();
        assert(!me.triggered());
        assert(deadlock([&] { (void) guard.lock(); }));
        assert(deadlock([&] { (void) guard.try_lock(); }));
        done.trigger();
        co_await wt;
        assert(me.triggered() && guard.owns_lock());
    }
    // the guard holds the mutex, although the event is gone
    assert(guard.owns_lock());
    assert(deadlock([&] { (void) guard.lock(); }));
    guard.unlock();

    // an attempt wrapped in another event lasts as long as that event does
    locked = m.try_lock();
    assert(locked);
    {
        cot::event e = cot::any(guard.lock(), cot::after(10s));
        assert(!e.triggered());
        assert(deadlock([&] { (void) guard.lock(); }));
    }
    m.unlock();
    assert(!guard.owns_lock());

    // `try_lock()` works after a timeout too
    locked = m.try_lock();
    assert(locked);
    x = co_await cot::first(guard.lock(), cot::after(1s));
    assert(x.index() == 1);
    assert(!guard.try_lock());
    m.unlock();
    assert(guard.try_lock() && guard.owns_lock());
    guard.unlock();

    // shared guards behave the same way
    locked = m.try_lock();
    assert(locked);
    cot::shared_lock sguard(m, std::defer_lock);
    x = co_await cot::first(sguard.lock(), cot::after(1s));
    assert(x.index() == 1);
    m.unlock();
    locked = m.try_lock();      // fails if the dead request was granted
    assert(locked && !sguard.owns_lock());
    {
        auto me = sguard.lock();
        m.unlock();
        assert(me.triggered() && sguard.owns_lock());
    }
    sguard.unlock();

    locked = m.try_lock();
    assert(locked);
    m.unlock();
    std::cerr << "test_lock_guard_timeout: ok\n";
}

// TEST: first() returns the earliest-completing task's result as a variant
cot::task<int> first_slow() {
    co_await cot::after(10h);
    co_return 999;
}
cot::task<std::string> first_fast() {
    co_await cot::after(1h);
    co_return std::string("winner");
}
cot::task<int> first_medium() {
    co_await cot::after(5h);
    co_return 3;
}
cot::task<> test_first() {
    auto start = cot::now();
    auto result = co_await cot::first(first_slow(), first_fast(), first_medium());
    // first_fast completes earliest (1h), so variant should hold index 1 (std::string)
    assert(result.index() == 1);
    assert(std::get<1>(result) == "winner");
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first: " << std::get<1>(result) << "\n";
}

// TEST: first() with an immediately-ready task
cot::task<int> first_immediate() {
    co_return 42;
}
cot::task<> test_first_immediate() {
    auto start = cot::now();
    auto result = co_await cot::first(first_immediate(), first_slow());
    assert(result.index() == 0);
    assert(std::get<0>(result) == 42);
    assert(cot::now() == start);
    std::cerr << "test_first_immediate: ok\n";
}

// TEST: first() where the last task wins
cot::task<> test_first_last_wins() {
    auto slow = []() -> cot::task<int> {
        co_await cot::after(10h);
        co_return 1;
    };
    auto fast = []() -> cot::task<double> {
        co_await cot::after(2h);
        co_return 7.5;
    };
    auto result = co_await cot::first(slow(), fast());
    assert(result.index() == 1);
    assert(std::get<double>(result) == 7.5);
    std::cerr << "test_first_last_wins: ok\n";
}

// TEST: first() with a mix of void and non-void tasks
cot::task<> test_first_void_wins() {
    auto fast_void = []() -> cot::task<> { co_await cot::after(1h); };
    auto slow_int = []() -> cot::task<int> {
        co_await cot::after(10h);
        co_return 999;
    };
    auto start = cot::now();
    auto result = co_await cot::first(slow_int(), fast_void());
    // void task wins — variant holds monostate at index 1
    assert(result.index() == 1);
    assert(std::holds_alternative<std::monostate>(result));
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_void_wins: ok\n";
}

cot::task<> test_first_nonvoid_beats_void() {
    auto slow_void = []() -> cot::task<> { co_await cot::after(10h); };
    auto fast_int = []() -> cot::task<int> {
        co_await cot::after(1h);
        co_return 42;
    };
    auto start = cot::now();
    auto result = co_await cot::first(fast_int(), slow_void());
    // int task wins — variant holds int at index 0
    assert(result.index() == 0);
    assert(std::get<int>(result) == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_nonvoid_beats_void: ok\n";
}

cot::task<> test_first_void_immediate() {
    auto imm_void = []() -> cot::task<> { co_return; };
    auto slow_int = []() -> cot::task<int> {
        co_await cot::after(10h);
        co_return 999;
    };
    auto start = cot::now();
    auto result = co_await cot::first(imm_void(), slow_int());
    assert(result.index() == 0);
    assert(std::holds_alternative<std::monostate>(result));
    assert(cot::now() == start);
    std::cerr << "test_first_void_immediate: ok\n";
}

// TEST: race() returns the earliest-completing task's result (same type)
cot::task<int> race_slow() {
    co_await cot::after(10h);
    co_return 999;
}
cot::task<int> race_fast() {
    co_await cot::after(1h);
    co_return 42;
}
cot::task<int> race_medium() {
    co_await cot::after(5h);
    co_return 100;
}
cot::task<> test_race() {
    auto start = cot::now();
    auto result = co_await cot::race(race_slow(), race_fast(), race_medium());
    assert(result == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race: " << result << "\n";
}

// TEST: race() with an immediately-ready task
cot::task<> test_race_immediate() {
    auto start = cot::now();
    auto imm = []() -> cot::task<int> { co_return 7; };
    auto result = co_await cot::race(imm(), race_slow());
    assert(result == 7);
    assert(cot::now() == start);
    std::cerr << "test_race_immediate: ok\n";
}

// TEST: race() where the last task wins
cot::task<> test_race_last_wins() {
    auto slow = []() -> cot::task<int> {
        co_await cot::after(10h);
        co_return 1;
    };
    auto fast = []() -> cot::task<int> {
        co_await cot::after(2h);
        co_return 99;
    };
    auto result = co_await cot::race(slow(), fast());
    assert(result == 99);
    std::cerr << "test_race_last_wins: ok\n";
}

// TEST: race() with a single task
cot::task<> test_race_single() {
    auto start = cot::now();
    auto result = co_await cot::race(race_fast());
    assert(result == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_single: ok\n";
}

// TEST: race() with zero arguments never completes
cot::task<> test_race_zero() {
    auto start = cot::now();
    auto result = co_await cot::attempt(cot::race<int>(), cot::after(1h));
    assert(!result.has_value());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_zero: ok\n";
}

// TEST: any(), all(), and attempt() accept const events
cot::task<> test_any_const_event() {
    auto start = cot::now();
    const cot::event e1 = cot::after(1h);
    const cot::event e2 = cot::after(2h);
    co_await cot::any(e1, cot::after(10h));
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    co_await cot::all(e1, e2);
    assert(cot::now() - start >= 2h && cot::now() - start < 3h);
    co_await cot::any(e2);
    auto r = co_await cot::attempt(race_slow(), e2);
    assert(!r.has_value());
    std::cerr << "test_any_const_event: ok\n";
}

// TEST: timers with past deadlines are triggered by the loop, not
// immediately, and don't move virtual time backwards
cot::task<> test_at_past_deadline() {
    auto& drv = *cot::driver::current;
    co_await cot::after(2h);
    auto start = cot::steady_now();

    cot::event a1 = cot::after(0h);
    cot::event a2 = cot::at(start - 1h);
    cot::event e1, e2, e3;
    drv.after(0h, e1);
    drv.at(start, e2);
    drv.at(start - 1h, e3);
    assert(!a1.triggered() && !a2.triggered());
    assert(!e1.triggered() && !e2.triggered() && !e3.triggered());

    co_await cot::all(a1, a2, e1, e2, e3);
    assert(cot::steady_now() >= start);
    assert(cot::steady_now() - start < 1min);

    // A later timer still advances time normally.
    co_await cot::after(1h);
    assert(cot::steady_now() - start >= 1h && cot::steady_now() - start < 2h);
    std::cerr << "test_at_past_deadline: ok\n";
}

// TEST: virtual time never goes backwards, even when the next timer is
// already due
cot::task<> test_time_never_backwards() {
    co_await cot::after(2h);
    co_await cot::asap();               // run from asap processing
    auto start = cot::steady_now();
    co_await cot::at(start - 1h);
    assert(cot::steady_now() >= start);

    // A timer due in one tick, racing a batch of asap tasks: the timer task
    // must not observe an earlier time than the asap tasks did.
    std::vector<cot::steady_time_point> seen;
    auto asap_task = [&]() -> cot::task<> {
        co_await cot::asap();
        seen.push_back(cot::steady_now());
    };
    std::vector<cot::task<>> ts;
    for (int i = 0; i < 10; ++i) {
        ts.push_back(asap_task());
    }
    co_await cot::after(cot::duration{1});
    for (auto t : seen) {
        assert(cot::steady_now() >= t);
    }
    std::cerr << "test_time_never_backwards: ok\n";
}

// TEST: a loop polling with `co_await after(0ms)` lets other tasks run
// (in virtual time, `after(0ms)` used to trigger immediately, so this spun)
cot::task<> test_after_zero_yields() {
    bool flag = false;
    auto setter = [&]() -> cot::task<> {
        co_await cot::asap();
        flag = true;
    };
    auto st = setter();
    int spins = 0;
    while (!flag) {
        assert(++spins < 100);
        co_await cot::after(0ms);
    }
    assert(st.done());
    std::cerr << "test_after_zero_yields: ok (" << spins << " spins)\n";
}

// TEST: loop() doesn't exit while asap() work is pending, even beyond the
// per-iteration asap quota
cot::task<> test_asap_over_quota() {
    int n = 0;
    auto spinner = [&]() -> cot::task<> {
        for (int i = 0; i != 10000; ++i) {
            co_await cot::asap();
            ++n;
        }
    };
    auto t = spinner();
    assert(!cot::driver::current->empty());
    co_await t;
    assert(n == 10000);
    std::cerr << "test_asap_over_quota: ok\n";
}

// TEST: a driver_guard that outlives clear() doesn't corrupt the guard
// count
cot::task<> test_guard_outlives_clear() {
    // runs synchronously, before the harness's loop()
    auto drv = cot::driver::current.get();
    std::optional<cot::driver_guard> g1(std::in_place);
    cot::clear();
    cot::loop();
    assert(drv->empty());
    std::optional<cot::driver_guard> g2(std::in_place); // counts: clearing done
    assert(!drv->empty());
    g1.reset();                         // does not release g2's count
    assert(!drv->empty());
    cot::driver_guard g3(std::move(*g2));
    g2.reset();
    assert(!drv->empty());
    g1.emplace();
    *g1 = std::move(g3);
    assert(!drv->empty());
    g1.reset();
    assert(drv->empty());
    co_await cot::after(1s);
    std::cerr << "test_guard_outlives_clear: ok\n";
}

// TEST: a task that reaches `co_await interest{}` after its caller is already
// awaiting it proceeds (awaiting a task expresses interest in it)
cot::task<int> interest_after_delay() {
    co_await cot::after(1h);
    co_await cot::interest{};
    co_return 42;
}
cot::task<> test_interest_after_await() {
    auto start = cot::now();
    int v = co_await interest_after_delay();
    assert(v == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_interest_after_await: ok\n";
}

// TEST: small_vector push_back/emplace_back of one of its own elements works
// when the push reallocates
cot::task<> test_small_vector_self_push() {
    std::string a(100, 'a'), b(100, 'b');
    small_vector<std::string, 2> v;
    v.push_back(a);
    v.push_back(b);
    v.push_back(v[0]);               // copy, reallocates (2 -> 4)
    assert(v.size() == 3 && v[0] == a && v[1] == b && v[2] == a);
    v.emplace_back(v[1]);            // copy, no reallocation
    v.emplace_back(v[2]);            // copy, reallocates (4 -> 8)
    assert(v.size() == 5 && v[3] == b && v[4] == a);
    for (int i = 0; i != 3; ++i) {
        v.push_back(std::string(1, char('x' + i)));
    }
    v.push_back(std::move(v[1]));    // move, reallocates (8 -> 16)
    assert(v.size() == 9 && v[8] == b);
    std::cerr << "test_small_vector_self_push: ok\n";
    co_return;
}

// TEST: first() with zero arguments never completes (and doesn't crash)
cot::task<> test_first_zero() {
    auto start = cot::now();
    auto result = co_await cot::attempt(cot::first(), cot::after(1h));
    assert(!result.has_value());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_zero: ok\n";
}

// TEST: race(t) on a single lvalue task is `t` itself (no wrapper)
cot::task<> test_race_single_lvalue() {
    auto t = race_fast();
    auto& r = cot::race(t);
    static_assert(std::is_same_v<decltype(cot::race(t)), cot::task<int>&>);
    assert(&r == &t);
    assert(co_await r == 42);
    assert(t.done() && co_await t == 42);
    std::cerr << "test_race_single_lvalue: ok\n";
}

// TEST: race() with void tasks
cot::task<> test_race_void() {
    auto start = cot::now();
    auto slow = []() -> cot::task<> { co_await cot::after(10h); };
    auto fast = []() -> cot::task<> { co_await cot::after(1h); };
    co_await cot::race(slow(), fast());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_void: ok\n";
}

// TEST: first() with event that wins over a task
cot::task<> test_first_event_wins() {
    auto slow_int = []() -> cot::task<int> {
        co_await cot::after(10h);
        co_return 999;
    };
    auto start = cot::now();
    auto result = co_await cot::first(slow_int(), cot::after(1h));
    // event completes first — variant holds monostate at index 1
    assert(result.index() == 1);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_event_wins: ok\n";
}

// TEST: first() with task that wins over an event
cot::task<> test_first_task_beats_event() {
    auto fast_int = []() -> cot::task<int> {
        co_await cot::after(1h);
        co_return 42;
    };
    auto start = cot::now();
    auto result = co_await cot::first(fast_int(), cot::after(10h));
    // task completes first — variant holds int at index 0
    assert(result.index() == 0);
    assert(std::get<0>(result) == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_task_beats_event: ok\n";
}

// TEST: first() with event as first argument, task second
cot::task<> test_first_event_first_arg() {
    auto slow_str = []() -> cot::task<std::string> {
        co_await cot::after(10h);
        co_return std::string("slow");
    };
    auto start = cot::now();
    auto result = co_await cot::first(cot::after(1h), slow_str());
    // event (index 0) wins
    assert(result.index() == 0);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_event_first_arg: ok\n";
}

// TEST: first() with event first, task wins
cot::task<> test_first_event_first_task_wins() {
    auto fast_int = []() -> cot::task<int> {
        co_await cot::after(1h);
        co_return 77;
    };
    auto start = cot::now();
    auto result = co_await cot::first(cot::after(10h), fast_int());
    // task (index 1) wins
    assert(result.index() == 1);
    assert(std::get<1>(result) == 77);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_first_event_first_task_wins: ok\n";
}

// TEST: first() with multiple events and tasks
cot::task<> test_first_mixed_three() {
    auto slow_int = []() -> cot::task<int> {
        co_await cot::after(10h);
        co_return 999;
    };
    auto start = cot::now();
    // task<int>, event(fast), event(slow) — middle event wins
    auto result = co_await cot::first(slow_int(), cot::after(2h), cot::after(8h));
    assert(result.index() == 1);
    assert(cot::now() - start >= 2h && cot::now() - start < 3h);
    std::cerr << "test_first_mixed_three: ok\n";
}

// TEST: first() with immediate task mixed with event
cot::task<> test_first_immediate_task_with_event() {
    auto imm = []() -> cot::task<int> { co_return 42; };
    auto start = cot::now();
    auto result = co_await cot::first(imm(), cot::after(10h));
    assert(result.index() == 0);
    assert(std::get<0>(result) == 42);
    assert(cot::now() == start);
    std::cerr << "test_first_immediate_task_with_event: ok\n";
}

// TEST: race() with event first, then void task — event wins
cot::task<> test_race_event_wins() {
    auto slow_void = []() -> cot::task<> { co_await cot::after(10h); };
    auto start = cot::now();
    co_await cot::race(cot::after(1h), slow_void());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_event_wins: ok\n";
}

// TEST: race() with event first, then void task — task wins
cot::task<> test_race_event_first_task_wins() {
    auto fast_void = []() -> cot::task<> { co_await cot::after(1h); };
    auto start = cot::now();
    co_await cot::race(cot::after(10h), fast_void());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_event_first_task_wins: ok\n";
}

// TEST: race() with void task first, then event
cot::task<> test_race_void_task_with_event() {
    auto slow_void = []() -> cot::task<> { co_await cot::after(10h); };
    auto start = cot::now();
    co_await cot::race(slow_void(), cot::after(1h));
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_void_task_with_event: ok\n";
}

// TEST: race() with multiple events and void tasks
cot::task<> test_race_mixed_many() {
    auto slow1 = []() -> cot::task<> { co_await cot::after(10h); };
    auto slow2 = []() -> cot::task<> { co_await cot::after(8h); };
    auto start = cot::now();
    co_await cot::race(cot::after(5h), slow1(), cot::after(2h), slow2());
    assert(cot::now() - start >= 2h && cot::now() - start < 3h);
    std::cerr << "test_race_mixed_many: ok\n";
}

// TEST: race() with two events
cot::task<> test_race_two_events() {
    auto start = cot::now();
    co_await cot::race(cot::after(5h), cot::after(1h));
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_race_two_events: ok\n";
}


// resolve{} tests

// A simple message port using resolve{} to avoid dropping messages
struct port {
    std::deque<int> mq;
    cot::event e;
    void enq(int m) {
        mq.push_back(m);
        e.trigger();
    }
    cot::task<int> recv() {
        do {
            while (mq.empty()) {
                cot::driver_guard guard;
                co_await e.arm();
            }
            co_await cot::resolve{};
        } while (mq.empty());
        auto m = mq.front();
        mq.pop_front();
        co_return m;
    }
    cot::task<int> recv2() {
        co_return co_await cot::forward(recv());
    }
    cot::task<int> recv3() {
        co_return co_await cot::forward(recv2());
    }
    cot::task<int> recvd1() {
        co_await cot::resolve{};
        co_await cot::asap();
        co_return co_await cot::forward(recv());
    }
    cot::task<int> recvd2() {
        co_await cot::resolve{};
        co_await cot::asap();
        co_return co_await cot::forward(recvd1());
    }
};

// TEST: first(recv(), recv()) does not drop messages
cot::task<> test_port_receive() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    auto m1 = co_await cot::first(p.recv(), p.recv());
    assert(m1.index() == 0);
    assert(std::get<0>(m1) == 1);
    auto m2 = co_await cot::first(p.recv(), p.recv());
    assert(m2.index() == 0);
    assert(std::get<0>(m2) == 2);
    std::cerr << "test_port_receive: ok\n";
}

// TEST: race(recv(), recv()) does not drop messages
cot::task<> test_resolution_race() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    auto m1 = co_await cot::race(p.recv(), p.recv());
    assert(m1 == 1);
    auto m2 = co_await cot::race(p.recv(), p.recv());
    assert(m2 == 2);
    auto m3 = co_await cot::race(p.recv());
    assert(m3 == 3);
    std::cerr << "test_resolution_race: ok\n";
}

// TEST: race works with task references
cot::task<> test_race_reference() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    auto t1 = p.recv(), t2 = p.recv(), t3 = p.recv();
    auto m1 = co_await cot::race(t1, t2);
    assert(t1.done());
    assert(!t2.done());
    assert(!t3.done());
    assert(m1 == 1);
    auto m2 = co_await cot::race(t3, t2);
    assert(t3.done());
    assert(!t2.done());
    assert(m2 == 2);
    auto m3 = co_await cot::race(t2);
    assert(t2.done());
    assert(m3 == 3);
    auto m3b = co_await t2;
    auto m3c = co_await t2;
    assert(m3b == 3 && m3c == 3);
    std::cerr << "test_race_reference: ok\n";
}

// TEST: a coroutine awaits a task it doesn't own (`co_await t`, where `t`
// lives elsewhere), and one of the two is destroyed. If the coroutine goes
// first, the task keeps running and must not resume it. If the task goes
// first, the coroutine never resumes and can be destroyed later.
cot::task<> test_await_reference_destroyed() {
    int resumed = 0;
    auto slow = [](int v) -> cot::task<int> {
        co_await cot::after(10s);
        co_return v;
    };
    auto waiter = [&](cot::task<int>& t) -> cot::task<int> {
        int v = co_await t;
        ++resumed;
        co_return v;
    };

    // destroyed directly
    auto t1 = slow(1);
    {
        auto w = waiter(t1);
        assert(!w.done());
    }
    co_await cot::after(20s);
    assert(t1.done() && resumed == 0);

    // destroyed because it lost an `attempt()`
    auto t2 = slow(2);
    auto r = co_await cot::attempt(waiter(t2), cot::after(1s));
    assert(!r);
    co_await cot::after(20s);
    assert(t2.done() && resumed == 0);

    // the tasks still hold their results
    assert(co_await t1 == 1 && co_await t2 == 2);

    // the awaited task is destroyed first
    {
        std::optional<cot::task<int>> t3(slow(3));
        auto w = waiter(*t3);
        t3.reset();
        co_await cot::after(20s);
        assert(!w.done() && resumed == 0);
    }
    std::cerr << "test_await_reference_destroyed: ok\n";
}

// TEST: attempt(recv(), timeout) does not drop messages on success
cot::task<> test_resolution_attempt() {
    port p;
    p.enq(1);
    p.enq(2);
    auto result = co_await cot::attempt(p.recv(), cot::after(10h));
    assert(result.has_value());
    assert(*result == 1);
    // second message is still in queue
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 2);
    std::cerr << "test_resolution_attempt: ok\n";
}

// TEST: attempt(recv(), timeout) — message arrives asynchronously, attempt resolves
cot::task<> test_resolution_attempt_delayed() {
    port p;
    auto enqueuer = [&]() -> cot::task<> {
        co_await cot::after(1h);
        p.enq(42);
    };
    enqueuer().detach();
    auto result = co_await cot::attempt(p.recv(), cot::after(10h));
    assert(result.has_value());
    assert(*result == 42);
    assert(p.mq.empty());
    std::cerr << "test_resolution_attempt_delayed: ok\n";
}

// TEST: task using resolve{} is cancelled before reaching resolution
cot::task<> test_resolution_cancelled_before() {
    port p;
    // no messages — recv() blocks on co_await e.arm(), never reaches resolve{}
    auto result = co_await cot::attempt(p.recv(), cot::after(1h));
    assert(!result.has_value());
    // queue is untouched
    assert(p.mq.empty());
    // subsequent recv still works
    p.enq(10);
    auto m = co_await p.recv();
    assert(m == 10);
    std::cerr << "test_resolution_cancelled_before: ok\n";
}

// TEST: direct co_await of a task using resolve{} — resolution is a no-op
cot::task<> test_resolution_direct_await() {
    port p;
    p.enq(42);
    auto m = co_await p.recv();
    assert(m == 42);
    assert(p.mq.empty());
    std::cerr << "test_resolution_direct_await: ok\n";
}

// TEST: resolve{} revocation — loser in first() doesn't consume
cot::task<> test_resolution_revocation() {
    port p;
    p.enq(1);
    p.enq(2);
    // two recv() tasks both see non-empty queue and reach resolve{}.
    // first() resolves the winner (consumes message 1); the loser is
    // destroyed at its resolution point without consuming.
    auto result = co_await cot::first(p.recv(), p.recv());
    assert(result.index() == 0);
    assert(std::get<0>(result) == 1);
    // without resolve{}, both tasks would dequeue — losing message 2.
    // with resolve{}, only the winner consumed, so message 2 remains.
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 2);
    std::cerr << "test_resolution_revocation: ok\n";
}

// TEST: resolvable() and resolve() API
cot::task<> test_resolution_api() {
    port p;
    // task that's already done: resolvable and resolve are true
    auto done_task = []() -> cot::task<int> { co_return 1; };
    auto t1 = done_task();
    assert(t1.done());
    assert(t1.resolvable());
    assert(t1.resolve());

    // task blocked on event: not resolvable
    auto t2 = p.recv();
    assert(!t2.done());
    assert(!t2.resolvable());
    assert(!t2.resolve());

    // task at resolution point: resolvable but not done until resolved
    p.enq(5);
    // recv() sees the message and hits resolve{}, which triggers completion
    co_await t2.resolution();
    assert(!t2.done());
    assert(t2.resolvable());
    // resolve() resumes the coroutine past resolve{}, it dequeues and completes
    assert(t2.resolve());
    assert(t2.done());
    auto m = co_await t2;
    assert(m == 5);

    t1.destroy();
    std::cerr << "test_resolution_api: ok\n";
}

// TEST: resolve{} with detach — detached task at resolution point is destroyed
cot::task<> test_resolution_detach() {
    port p;
    p.enq(1);
    auto t = p.recv();
    // wait for the task to reach its resolution point
    co_await t.resolution();
    assert(t.resolvable());
    // detaching a resolvable task destroys it; message is NOT consumed
    t.detach();
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 1);
    std::cerr << "test_resolution_detach: ok\n";
}

// TEST: resolve{} with void task
cot::task<> test_resolution_void() {
    int count = 0;
    auto guarded_increment = [&]() -> cot::task<> {
        co_await cot::resolve{};
        ++count;
    };
    // first() with two void tasks — only one should increment
    co_await cot::first(guarded_increment(), guarded_increment());
    assert(count == 1);
    std::cerr << "test_resolution_void: ok\n";
}

// TEST: multiple resolve{} points in sequence
cot::task<> test_resolution_multiple() {
    int phase = 0;
    auto multi_resolve = [&]() -> cot::task<int> {
        co_await cot::resolve{};
        phase = 1;
        co_await cot::resolve{};
        phase = 2;
        co_return 99;
    };
    auto t = multi_resolve();
    co_await t.resolution();
    assert(t.resolvable());
    assert(phase == 0);
    assert(t.resolve());
    // resolve() runs through both resolution points to completion
    assert(phase == 2);
    assert(t.done());
    auto v = co_await t;
    assert(v == 99);
    std::cerr << "test_resolution_multiple: ok\n";
}

// TEST: cot::race() must resolve multiple times
cot::task<> test_race_resolution_multiple() {
    port p;
    p.enq(1);
    p.enq(2);
    auto result = co_await cot::first(p.recvd2(), cot::after(10h));
    assert(result.index() == 0);
    assert(std::get<0>(result) == 1);
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 2);
    std::cerr << "test_race_resolution_multiple: ok\n";
}

// TEST: forward a task with no resolution point (completes immediately)
cot::task<int> forward_immediate() {
    co_return co_await cot::forward(immediate());
}
cot::task<> test_forward_no_resolve() {
    auto v = co_await forward_immediate();
    assert(v == 42);
    // race: both complete immediately, no resolution point
    auto v2 = co_await cot::race(forward_immediate(), forward_immediate());
    assert(v2 == 42);
    // attempt: completes before timeout
    auto v3 = co_await cot::attempt(forward_immediate(), cot::after(1h));
    assert(v3.has_value());
    assert(*v3 == 42);
    std::cerr << "test_forward_no_resolve: ok\n";
}

// TEST: forward a task that has already completed before co_await
cot::task<> test_forward_already_done() {
    auto inner = immediate(); // runs to completion (initial_suspend = never)
    assert(inner.done());
    auto outer = [&]() -> cot::task<int> {
        co_return co_await cot::forward(std::move(inner));
    };
    auto v = co_await outer();
    assert(v == 42);
    std::cerr << "test_forward_already_done: ok\n";
}

// TEST: forward + attempt — inner times out
cot::task<int> forward_slow() {
    co_return co_await cot::forward(very_slow_value());
}
cot::task<> test_forward_attempt_cancelled() {
    auto start = cot::now();
    auto result = co_await cot::attempt(forward_slow(), cot::after(1h));
    assert(!result.has_value());
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_forward_attempt_cancelled: ok\n";
}

// TEST: forward + attempt — inner succeeds
cot::task<int> forward_slow_value() {
    co_return co_await cot::forward(slow_value());
}
cot::task<> test_forward_attempt_success() {
    auto start = cot::now();
    auto result = co_await cot::attempt(forward_slow_value(), cot::after(10h));
    assert(result.has_value());
    assert(*result == 77);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_forward_attempt_success: ok\n";
}

// TEST: plain co_await on a forwarding wrapper where inner completes async
cot::task<> test_forward_plain_await() {
    auto start = cot::now();
    auto v = co_await forward_slow_value();
    assert(v == 77);
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_forward_plain_await: ok\n";
}

// TEST: forward then normal await — stale forward_ must not be chased.
// The coroutine itself must do `co_await cot::forward(...)` so that its own
// promise gets forward_ set; a subsequent normal co_await in the same
// coroutine must not leave that stale pointer to be dereferenced.
// Wrapping in attempt() forces resolve() which dereferences forward_.
cot::task<int> forward_then_normal() {
    int x = co_await cot::forward(slow_value());   // sets this->forward_
    int y = co_await slow_value();                  // normal await
    co_return x + y;
}
cot::task<> test_forward_then_normal_await() {
    test_incomplete = true;
    auto start = cot::now();
    auto result = co_await cot::attempt(forward_then_normal(), cot::after(10h));
    assert(result.has_value());
    assert(*result == 154);
    assert(cot::now() - start >= 2h && cot::now() - start < 3h);
    std::cerr << "test_forward_then_normal_await: ok\n";
    test_incomplete = false;
}

// TEST: awaiting a resolved forward() triggers resolution event
cot::task<> test_forward_triggers_resolution() {
    test_incomplete = true;
    auto resolve_then_immediate = [&]() -> cot::task<int> {
        co_await cot::describe("resolve_then_immediate");
        co_await cot::resolve{};
        co_return co_await immediate();
    };
    cot::event e1, e2;
    auto mainf = [&]() -> cot::task<int> {
        co_await cot::describe("main");
        co_await e1;
        auto i = co_await cot::forward(resolve_then_immediate());
        co_await e2;
        co_return i;
    };
    auto main = mainf();
    auto resolver = [&]() -> cot::task<> {
        co_await cot::describe("resolver");
        auto re = main.resolution();
        e1.trigger();
        co_await re;
        e2.trigger();
    };
    resolver().detach();
    cot::driver_guard guard;
    auto result = co_await main;
    assert(result == 42);
    std::cerr << "test_forward_triggers_resolution: ok\n";
    test_incomplete = false;
}

// TEST: forward resolution propagates when no active awaiter (else-if branch)
// Inner resolves, is forwarded to main, but nobody co_awaits main yet.
// Resolution should propagate up via resolution_point().
cot::task<> test_forward_resolution_no_active_awaiter() {
    test_incomplete = true;
    auto resolve_then_immediate = []() -> cot::task<int> {
        co_await cot::resolve{};
        co_return co_await immediate();
    };
    // main forwards inner; inner hits resolve{} eagerly before anyone awaits main
    auto mainf = [&]() -> cot::task<int> {
        co_return co_await cot::forward(resolve_then_immediate());
    };
    auto main = mainf();
    // main is not yet co_awaited; inner resolved, forward link exists,
    // but no active awaiter. resolution should have propagated.
    assert(main.resolvable());
    auto re = main.resolution();
    assert(re.triggered());
    // now co_await to drive to completion
    auto result = co_await main;
    assert(result == 42);
    std::cerr << "test_forward_resolution_no_active_awaiter: ok\n";
    test_incomplete = false;
}

// TEST: resolution event obtained before forward link, then forward resolves
cot::task<> test_forward_resolution_event_before_link() {
    test_incomplete = true;
    port p;
    auto mainf = [&]() -> cot::task<int> {
        co_return co_await cot::forward(p.recv());
    };
    auto main = mainf();
    // get resolution event before inner has resolved
    auto re = main.resolution();
    assert(!re.triggered());
    // deliver a message and yield so recv runs and hits resolve{}
    p.enq(99);
    co_await cot::asap();
    // resolution should have propagated through the forward chain
    assert(re.triggered());
    auto result = co_await main;
    assert(result == 99);
    std::cerr << "test_forward_resolution_event_before_link: ok\n";
    test_incomplete = false;
}

// TEST: multiple sequential resolve points through forward
// After driving past the first resolve point, the task waits on a timer,
// then hits a second resolve point. Verify that both resolution events
// fire and that resolve() drives the task to completion.
cot::task<> test_forward_multiple_resolve_points() {
    test_incomplete = true;
    int resolve_count = 0;
    auto multi_resolve = [&]() -> cot::task<int> {
        co_await cot::resolve{};
        ++resolve_count;
        co_await cot::after(1h);
        co_await cot::resolve{};
        ++resolve_count;
        co_return 42;
    };
    auto mainf = [&]() -> cot::task<int> {
        co_return co_await cot::forward(multi_resolve());
    };
    auto main = mainf();
    // first resolve point reached
    assert(main.resolvable());
    // drive past first resolve
    main.resolve();
    assert(resolve_count == 1);
    // task is now suspended on after(1h); not resolvable
    assert(!main.resolvable());
    assert(!main.done());
    // wait for second resolve (timer fires, then second resolve{} is hit)
    co_await main.resolution();
    assert(main.resolvable());
    assert(resolve_count == 1);
    // drive past second resolve — task completes
    assert(main.resolve());
    assert(resolve_count == 2);
    assert(main.done());
    auto result = co_await main;
    assert(result == 42);
    std::cerr << "test_forward_multiple_resolve_points: ok\n";
    test_incomplete = false;
}

// TEST: after prepare_awaiter drives a forwarded inner past its first resolve
// point (via the active_awaiter path), inner's resolving_ and resolution_
// must be cleared. Otherwise, when inner hits a second resolve point, the
// stale resolution_ (already triggered) swallows the notification and
// anyone awaiting the second resolution event hangs.
cot::task<> test_forward_stale_resolving() {
    test_incomplete = true;
    auto start = cot::now();
    cot::system_time_point resolved1, resolved2;
    auto resolve_then_hour_f = [&]() -> cot::task<int> {
        co_await cot::describe("resolve_then_hour");
        co_await cot::resolve{};
        resolved1 = cot::now();
        co_await cot::after(1h);
        co_return 42;
    };
    auto resolve_then_hour = cot::forward(resolve_then_hour_f());

    auto resolved_at_30m_f = [&]() -> cot::task<> {
        co_await cot::describe("30m_delayed");
        co_await cot::after(30min);
        co_await resolve_then_hour.resolution();
        resolved2 = cot::now();
    };
    resolved_at_30m_f().detach();

    auto forwarder_f = [&]() -> cot::task<int> {
        co_await cot::describe("forwarder");
        co_await cot::resolve{};
        co_await cot::after(1ms);
        co_return co_await resolve_then_hour;
    };
    int x = co_await forwarder_f();

    assert(x == 42);
    assert(cot::now() - start >= 1h && cot::now() - start < 70min);
    assert(resolved1 - start < 1s);
    co_await cot::after(1s);
    assert(resolved2 - start >= 1h && cot::now() - start < 70min);
    std::cerr << "test_forward_stale_resolving: ok\n";
    test_incomplete = false;
}

// TEST: forward + resolution revocation — loser doesn't consume
cot::task<> test_forward_revocation() {
    port p;
    p.enq(1);
    p.enq(2);
    auto result = co_await cot::first(p.recv2(), p.recv2());
    assert(result.index() == 0);
    assert(std::get<0>(result) == 1);
    // only the winner consumed; message 2 remains
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 2);
    std::cerr << "test_forward_revocation: ok\n";
}

// TEST: forward + resolution API — resolvable/resolve work through forward
cot::task<> test_forward_api() {
    port p;
    auto t = p.recv2();
    assert(!t.done());
    assert(!t.resolvable());
    assert(!t.resolve());

    p.enq(7);
    co_await t.resolution();
    assert(!t.done());
    assert(t.resolvable());
    assert(t.resolve());
    assert(t.done());
    auto m = co_await t;
    assert(m == 7);
    std::cerr << "test_forward_api: ok\n";
}

// TEST: deep forward chain (recv3 = forward(forward(recv)))
cot::task<> test_forward_deep_chain() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    // direct await through double-forwarding
    auto m1 = co_await p.recv3();
    assert(m1 == 1);
    // race through double-forwarding
    auto m2 = co_await cot::race(p.recv3(), p.recv3());
    assert(m2 == 2);
    // attempt through double-forwarding
    auto m3 = co_await cot::attempt(p.recv3(), cot::after(10h));
    assert(m3.has_value());
    assert(*m3 == 3);
    std::cerr << "test_forward_deep_chain: ok\n";
}

// TEST: deep forward chain + resolution API — resolution()/resolvable()/resolve()
// must work through a double-forward chain (recv3 = forward(forward(recv))).
// active_awaiter() must walk two forward_ pointers to find the real awaiter.
cot::task<> test_forward_deep_chain_resolution() {
    test_incomplete = true;
    port p;
    auto t = p.recv3();
    assert(!t.done());
    assert(!t.resolvable());
    assert(!t.resolve());

    p.enq(7);
    // resolution must propagate through two forward links
    co_await t.resolution();
    assert(!t.done());
    assert(t.resolvable());
    // resolve() must walk active_awaiter() through two forward_ pointers
    assert(t.resolve());
    assert(t.done());
    auto m = co_await t;
    assert(m == 7);
    std::cerr << "test_forward_deep_chain_resolution: ok\n";
    test_incomplete = false;
}

// TEST: resolution event obtained on deep forward chain, then task destroyed
// before inner resolves. The resolution event must not fire, no crash, and
// a concurrent observer holding the event must time out.
cot::task<> test_forward_deep_resolution_vs_destroy() {
    test_incomplete = true;
    port p;

    // Part 1: destroy before resolve, resolution event must not fire
    {
        auto t = p.recv3();
        auto re = t.resolution();
        assert(!re.triggered());
        t.destroy();
        assert(!re.triggered());
    }

    // Part 2: detach at resolution point through deep chain — message
    // must not be consumed (extends test_forward_detach to double-forward)
    {
        p.enq(1);
        auto t = p.recv3();
        co_await t.resolution();
        assert(t.resolvable());
        t.detach();
        assert(p.mq.size() == 1);
        assert(p.mq.front() == 1);
        p.mq.clear();
    }

    // Part 3: concurrent observer holds resolution event; task is destroyed
    // via timer. Observer must time out, not hang.
    {
        auto t = p.recv3();
        auto re = t.resolution();
        auto destroyer = [&]() -> cot::task<> {
            co_await cot::after(30min);
            t.destroy();
        };
        destroyer().detach();
        auto wait_for_re = [&]() -> cot::task<> {
            co_await re;
        };
        auto obs_result = co_await cot::attempt(wait_for_re(), cot::after(1h));
        // should timeout at 1h since task was destroyed at 30min
        assert(!obs_result.has_value());
    }

    std::cerr << "test_forward_deep_resolution_vs_destroy: ok\n";
    test_incomplete = false;
}

// TEST: all() with resolution events from forwarded tasks at different depths.
// Two forwarded tasks (recv2 and recv3) resolve at different times. Using
// all(t1.resolution(), t2.resolution()) must wait for both resolution events
// to propagate through their respective forward chains.
cot::task<> test_forward_all_resolution() {
    test_incomplete = true;
    port p1, p2;
    auto t1 = p1.recv2();  // single forward
    auto t2 = p2.recv3();  // double forward

    // obtain resolution events before any messages arrive
    auto both = cot::all(t1.resolution(), t2.resolution());

    // deliver messages at different times
    auto deliverer = [&]() -> cot::task<> {
        p1.enq(10);
        co_await cot::after(1h);
        p2.enq(20);
    };
    deliverer().detach();

    auto start = cot::now();
    co_await both;
    // all() must not fire until the second message propagates through
    // the double-forward chain at 1h
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);

    assert(t1.resolvable());
    assert(t2.resolvable());
    assert(t1.resolve());
    assert(t2.resolve());
    auto v1 = co_await t1;
    auto v2 = co_await t2;
    assert(v1 == 10);
    assert(v2 == 20);
    std::cerr << "test_forward_all_resolution: ok\n";
    test_incomplete = false;
}

// TEST: forward + void task
cot::task<> test_forward_void() {
    int count = 0;
    auto guarded = [&]() -> cot::task<> {
        co_await cot::resolve{};
        ++count;
    };
    auto forward_guarded = [&]() -> cot::task<> {
        co_return co_await cot::forward(guarded());
    };
    co_await cot::first(forward_guarded(), forward_guarded());
    assert(count == 1);
    std::cerr << "test_forward_void: ok\n";
}

// TEST: completion of inner task must not make a non-forwarding outer
// appear resolvable. resolution_point() is called on every completion, but
// it must only propagate resolving_ through forwarding links. Without
// the guard, the outer would appear resolvable after the inner completes,
// and resolve() would resume it past its second co_await prematurely.
cot::task<> test_resolve_no_propagate_without_forward() {
    auto inner = []() -> cot::task<int> {
        co_await cot::after(1h);
        co_return 42;
    };
    // Non-forwarding wrapper that does additional work after inner completes
    auto wrapper = [&]() -> cot::task<int> {
        auto v = co_await inner();
        co_await cot::after(100h);
        co_return v;
    };
    auto start = cot::now();
    // wrapper takes 101h total; the 10h timeout should fire first
    auto result = co_await cot::attempt(wrapper(), cot::after(10h));
    assert(!result.has_value());
    assert(cot::now() - start >= 10h && cot::now() - start < 11h);
    std::cerr << "test_resolve_no_propagate_without_forward: ok\n";
}

// TEST: race(recv2(), recv2()) does not drop messages
cot::task<> test_resolution_race_transparent() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    p.enq(4);
    p.enq(5);
    auto m1 = co_await cot::race(p.recv2(), p.recv2());
    assert(m1 == 1);
    auto m2 = co_await cot::race(p.recv3(), p.recv3());
    assert(m2 == 2);
    auto m3 = co_await cot::race(p.recv2());
    assert(m3 == 3);
    auto m4 = co_await p.recv3();
    assert(m4 == 4);
    std::cerr << "test_resolution_race_transparent: ok\n";
}

// TEST: race(recv(), recv(), recv()) == race(recv(), race(recv(), recv()))
cot::task<> test_resolution_race_forwards_immediate() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    p.enq(4);
    p.enq(5);
    auto m1 = co_await cot::race(p.recv(), cot::race(p.recv(), p.recv()));
    assert(m1 == 1);
    auto m4 = co_await p.recv();
    assert(m4 == 2);
    std::cerr << "test_resolution_race_forwards_immediate: ok\n";
}

// TEST: wrapping in single-argument `race` preserves semantics
cot::task<> test_resolution_race_forwards_immediate_2() {
    port p;
    p.enq(1);
    p.enq(2);
    p.enq(3);
    p.enq(4);
    p.enq(5);
    auto m1 = co_await cot::race(cot::race(p.recv()), cot::race(cot::race(p.recv()), cot::race(p.recv())));
    assert(m1 == 1);
    auto m4 = co_await cot::race(p.recv());
    assert(m4 == 2);
    std::cerr << "test_resolution_race_forwards_immediate_2: ok\n";
}

// TEST: race(recv2(), recv2()) does not drop messages
cot::task<> test_resolution_race_transparent_delayed() {
    port p;
    auto enq_task = [&]() -> cot::task<> {
        co_await cot::after(1s);
        p.enq(1);
        p.enq(2);
        p.enq(3);
        p.enq(4);
        p.enq(5);
    };
    enq_task().detach();
    auto m1 = co_await cot::race(p.recv2(), p.recv2());
    assert(m1 == 1);
    auto m2 = co_await cot::race(p.recv3(), p.recv3());
    assert(m2 == 2);
    auto m3 = co_await cot::race(p.recv2());
    assert(m3 == 3);
    auto m4 = co_await p.recv3();
    assert(m4 == 4);
    std::cerr << "test_resolution_race_transparent_delayed: ok\n";
}

// TEST: race(recv(), recv(), recv()) == race(recv(), race(recv(), recv()))
cot::task<> test_resolution_race_forwards() {
    port p;
    auto enq_task = [&]() -> cot::task<> {
        co_await cot::after(1s);
        p.enq(1);
        p.enq(2);
        p.enq(3);
        p.enq(4);
        p.enq(5);
    };
    enq_task().detach();
    auto m1 = co_await cot::race(p.recv(), cot::race(p.recv(), p.recv()));
    assert(m1 == 1);
    auto m4 = co_await p.recv();
    assert(m4 == 2);
    std::cerr << "test_resolution_race_forwards: ok\n";
}

// TEST: plain co_await forward(recv()) with delayed messages (async resolve{})
cot::task<> test_forward_plain_await_with_resolve() {
    port p;
    auto enq_task = [&]() -> cot::task<> {
        co_await cot::after(1s);
        p.enq(42);
    };
    enq_task().detach();
    auto m = co_await p.recv2();
    assert(m == 42);
    // also test deep chain
    auto enq_task2 = [&]() -> cot::task<> {
        co_await cot::after(1s);
        p.enq(99);
    };
    enq_task2().detach();
    auto m2 = co_await p.recv3();
    assert(m2 == 99);
    std::cerr << "test_forward_plain_await_with_resolve: ok\n";
}

// TEST: forward + first with delayed messages
cot::task<> test_forward_first_delayed() {
    port p;
    auto enq_task = [&]() -> cot::task<> {
        co_await cot::after(1s);
        p.enq(1);
        p.enq(2);
    };
    enq_task().detach();
    auto result = co_await cot::first(p.recv2(), p.recv2());
    assert(result.index() == 0);
    assert(std::get<0>(result) == 1);
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 2);
    std::cerr << "test_forward_first_delayed: ok\n";
}

// TEST: deep forward chain with delayed messages
cot::task<> test_forward_deep_chain_delayed() {
    port p;
    auto enq_task = [&]() -> cot::task<> {
        co_await cot::after(1s);
        p.enq(1);
        p.enq(2);
        p.enq(3);
    };
    enq_task().detach();
    auto m1 = co_await p.recv3();
    assert(m1 == 1);
    auto m2 = co_await cot::race(p.recv3(), p.recv3());
    assert(m2 == 2);
    auto m3 = co_await cot::attempt(p.recv3(), cot::after(10h));
    assert(m3.has_value());
    assert(*m3 == 3);
    std::cerr << "test_forward_deep_chain_delayed: ok\n";
}

// TEST: forward + exception propagation
cot::task<int> forward_throwing() {
    co_return co_await cot::forward(throwing());
}
cot::task<> test_forward_exception() {
    auto start = cot::now();
    try {
        (void) co_await forward_throwing();
        assert(false && "BUG: should not reach here");
    } catch (const std::runtime_error& e) {
        assert(std::string(e.what()) == "boom");
    }
    assert(cot::now() - start >= 1h && cot::now() - start < 2h);
    std::cerr << "test_forward_exception: ok\n";
}

// TEST: detach a forwarding wrapper (inner coroutine dies with wrapper)
cot::task<> test_forward_detach() {
    port p;
    p.enq(1);
    // recv2 starts; recv finds message, hits resolve{}; recv2.resolving_ = true
    auto t = p.recv2();
    assert(t.resolvable());
    t.detach();
    // detach destroys recv2 (resolving_), which destroys recv.
    // message 1 was never dequeued (recv was at resolve{}, not past it).
    assert(p.mq.size() == 1);
    assert(p.mq.front() == 1);
    co_await cot::asap();
    std::cerr << "test_forward_detach: ok\n";
}

// TEST: start() is called before the combinator loop. A lazy task that
// becomes resolvable (not just done) after start+resume should be found
// by the combinator on its second iteration, without needing start()
// to be called again inside the loop.
cot::task<int> lazy_value(int v) {
    co_await cot::interest{};
    co_return v;
}
cot::task<> test_start_before_resolve() {
    // lazy_value suspends at interest{}. race starts it before the loop.
    // On the first iteration, lazy_value hasn't resumed yet (interest just
    // schedules it), so immediate() wins via find_resolved. This verifies
    // that start() happened (lazy_value would never complete without it).
    auto v = co_await cot::race(lazy_value(10), immediate());
    assert(v == 42);
    // The critical scenario: a lazy task modifies global state after
    // interest{}, and code between creating the combinator and co_awaiting
    // it depends on that state change. If start() happens after resolve{},
    // the combinator suspends at resolve{} (no awaiter yet) before starting
    // the lazy task, so the state change never happens → deadlock.
    cot::event ready;
    auto lazy_setup = [&]() -> cot::task<int> {
        co_await cot::interest{};
        ready.trigger();
        co_await cot::after(1h);
        co_return 99;
    };
    auto slow = []() -> cot::task<int> {
        co_await cot::after(100h);
        co_return 0;
    };
    auto raced = cot::race(lazy_setup(), slow());
    co_await ready;
    auto v2 = co_await raced;
    assert(v2 == 99);
    std::cerr << "test_start_before_resolve: ok\n";
}

// TEST: attempt needs co_await resolve{} so outer combinators can revoke it.
// Without resolve{} in attempt, both attempts would drive their recv() to
// completion (dequeuing both messages) before first could intervene.
cot::task<> test_attempt_needs_resolve() {
    port p;
    p.enq(1);
    p.enq(2);
    auto result = co_await cot::first(
        cot::attempt(p.recv(), cot::after(10h)),
        cot::attempt(p.recv(), cot::after(10h))
    );
    // first should only let one attempt complete; the other is revoked
    auto v = (result.index() == 0) ? *std::get<0>(result) : *std::get<1>(result);
    assert(v == 1 || v == 2);
    // one message must remain unconsumed
    assert(p.mq.size() == 1);
    std::cerr << "test_attempt_needs_resolve: ok\n";
}

// TEST: empty tasks (default-constructed, no coroutine) are safe to examine
cot::task<> test_empty_task() {
    cot::task<int> t;
    assert(t.empty());
    assert(!t.done());
    assert(!t.resolvable());
    assert(!t.resolve());
    // resolution() on empty task returns a default (untriggered) event
    auto e = t.resolution();
    assert(!e.triggered());
    // start/detach/destroy are no-ops on empty tasks
    t.start();
    t.detach();
    t.destroy();
    // forwarding an empty task returns an empty task
    assert(cot::forward(cot::task<int>()).empty());
    // void variant
    cot::task<> tv;
    assert(tv.empty());
    assert(!tv.done());
    assert(!tv.resolvable());
    assert(!tv.resolve());
    co_await cot::asap();
    std::cerr << "test_empty_task: ok\n";
}

// TEST: events that trigger at the same logical time run their waiters in
// the order the events were registered: asap() events first, then timers by
// expiration time
cot::task<> test_event_order() {
    std::vector<int> order;
    auto awaiter = [&](int n, cot::event e) -> cot::task<> {
        co_await e;
        order.push_back(n);
    };
    auto t0 = awaiter(0, cot::asap());
    auto t1 = awaiter(1, cot::asap());
    auto t2 = awaiter(2, cot::after(5ms));
    auto t3 = awaiter(3, cot::after(10ms));
    auto t4 = awaiter(4, cot::after(10ms));
    auto t5 = awaiter(5, cot::after(5ms));     // earlier expiration time
    co_await cot::after(1s);
    assert((order == std::vector<int>{0, 1, 2, 5, 3, 4}));
    std::cerr << "test_event_order: ok\n";
}

// TEST: copies of an event share one underlying occurrence, which
// `operator==` compares; `event{nullptr}` is already triggered; `arm()`
// replaces a triggered event with a fresh one, leaves an untriggered event
// alone, and returns the event it was called on
cot::task<> test_event_copies_arm() {
    cot::event e;
    cot::event e_copy = e;
    assert(e == e_copy);
    assert(e != cot::event());          // a new event is a new occurrence
    assert(!e.triggered() && !e_copy.triggered());

    // arm() on an untriggered event changes nothing
    cot::event& armed = e.arm();
    assert(&armed == &e && e == e_copy && !e.triggered());

    e.trigger();
    assert(e.triggered() && e_copy.triggered());
    e_copy.trigger();                   // events are one-shot
    assert(e.triggered() && e_copy.triggered() && e == e_copy);

    // arm() on a triggered event rearms `e`, not its copies
    cot::event& rearmed = e.arm();
    assert(&rearmed == &e && e != e_copy);
    assert(!e.triggered() && e_copy.triggered());

    cot::event pre{nullptr};
    assert(pre.triggered());
    std::cerr << "test_event_copies_arm: ok\n";
    co_return;
}

// TEST: a driver's virtual clock starts at a fixed timestamp and jumps
// forward to the next timer; at() triggers at an absolute time
cot::task<> test_virtual_clock() {
    cot::system_time_point morning
        = std::chrono::sys_days{2021y / 10 / 12} + 20h + 21min + 9s;
    assert(cot::now() == morning);
    co_await cot::after(10000h);
    cot::system_time_point evening
        = std::chrono::sys_days{2022y / 12 / 3} + 12h + 21min + 9s;
    assert(std::chrono::floor<std::chrono::seconds>(cot::now()) == evening);

    cot::system_time_point t1 = cot::now() + 2h;
    co_await cot::at(t1);
    assert(cot::now() >= t1 && cot::now() - t1 < 1min);
    cot::steady_time_point t2 = cot::steady_now() + 3h;
    co_await cot::at(t2);
    assert(cot::steady_now() >= t2 && cot::steady_now() - t2 < 1min);
    assert(cot::now() - evening >= 5h && cot::now() - evening < 6h);
    std::cerr << "test_virtual_clock: ok\n";
}

// TEST: destroying a `task` destroys its coroutine; `detach()` lets the
// coroutine run to completion, after which its memory is freed; a task is
// empty once it has been detached, destroyed, or moved from
cot::task<> test_task_lifetime() {
    std::vector<int> log;
    // `frame` is copied into the coroutine frame, so its use count tells
    // whether the frame exists
    auto printer = [&](int i, std::shared_ptr<int>) -> cot::task<> {
        log.push_back(i);               // began
        co_await cot::asap();
        log.push_back(-i);              // completed
    };
    auto frame = std::make_shared<int>(0);

    (void) printer(1, frame);           // `task` destroyed → coroutine destroyed
    assert(frame.use_count() == 1);
    auto t2 = printer(2, frame);        // `task` preserved → coroutine lives
    auto t3 = printer(3, frame);
    assert(!t3.empty());
    t3.detach();                        // `task` detached → coroutine lives
    assert(t3.empty() && frame.use_count() == 3);

    co_await cot::after(1s);
    assert((log == std::vector<int>{1, 2, 3, -2, -3}));
    assert(t2.done());
    assert(frame.use_count() == 2);     // the detached coroutine freed itself

    t2.destroy();
    assert(t2.empty() && frame.use_count() == 1);

    auto t4 = printer(4, frame);
    cot::task<> t5 = std::move(t4);
    assert(t4.empty() && !t5.empty());
    co_await t5;
    assert(log.back() == -4);
    std::cerr << "test_task_lifetime: ok\n";
}

// TEST: a task passed to a combinator by value (a temporary, or a named
// task with std::move) is destroyed when it loses; a task passed by
// reference keeps running
cot::task<> test_combinator_task_lifetime() {
    std::vector<int> log;
    auto print_after = [&](cot::duration time, int i) -> cot::task<> {
        co_await cot::after(time);
        log.push_back(i);
    };

    // by value
    co_await cot::first(print_after(10s, 10), print_after(20s, 20));
    co_await cot::after(40s);
    assert((log == std::vector<int>{10}));

    // by reference
    log.clear();
    {
        auto p10 = print_after(10s, 10), p20 = print_after(20s, 20);
        co_await cot::first(p10, p20);
        assert(p10.done() && !p20.done());
        co_await cot::after(40s);
        assert(p20.done());
        assert((log == std::vector<int>{10, 20}));
    }

    // by move
    log.clear();
    {
        auto p10 = print_after(10s, 10), p20 = print_after(20s, 20);
        co_await cot::first(std::move(p10), std::move(p20));
        co_await cot::after(40s);
        assert((log == std::vector<int>{10}));
    }

    // attempt() follows the same rule
    log.clear();
    auto p30 = print_after(30s, 30);
    auto r = co_await cot::attempt(p30, cot::after(1s));
    assert(!r && !p30.done());
    co_await p30;
    assert((log == std::vector<int>{30}));
    std::cerr << "test_combinator_task_lifetime: ok\n";
}

// TEST: combinator result types: attempt() gives a std::optional, first() a
// std::variant in which std::monostate stands for events and void tasks, and
// race() the tasks' own type; attempt() exits when any of its events
// triggers
cot::task<> test_combinator_types() {
    auto int_task = []() -> cot::task<int> {
        co_await cot::after(3h);
        co_return 3;
    };
    auto string_task = []() -> cot::task<std::string> {
        co_await cot::after(4h);
        co_return std::string("four");
    };
    auto void_task = []() -> cot::task<> { co_await cot::after(5h); };

    auto start = cot::now();
    auto a = co_await cot::attempt(int_task(), cot::after(10h), cot::after(1h));
    static_assert(std::is_same_v<decltype(a), std::optional<int>>);
    assert(!a && cot::now() - start >= 1h && cot::now() - start < 2h);

    auto f = co_await cot::first(int_task(), string_task(), cot::after(2h), void_task());
    static_assert(std::is_same_v<decltype(f),
        std::variant<int, std::string, std::monostate, std::monostate>>);
    assert(f.index() == 2);

    auto r = co_await cot::race(int_task(), int_task());
    static_assert(std::is_same_v<decltype(r), int>);
    assert(r == 3);
    std::cerr << "test_combinator_types: ok\n";
}

// TEST: poll() runs the driver once and returns true while the driver has
// outstanding work; `while (poll()) {}` runs tasks to completion like loop()
cot::task<> test_poll() {
    // runs synchronously, before the harness's loop()
    assert(!cot::poll());               // nothing to do
    int steps = 0;
    auto worker = [&]() -> cot::task<> {
        co_await cot::asap();
        ++steps;
        co_await cot::after(1h);
        ++steps;
        co_await cot::after(1h);
        ++steps;
    };
    auto start = cot::now();
    auto t = worker();
    assert(steps == 0);
    assert(cot::poll());                // runs the asap() batch
    assert(steps >= 1 && !t.done());
    while (cot::poll()) {
    }
    assert(steps == 3 && t.done());
    assert(cot::now() - start >= 2h);
    assert(!cot::poll());
    std::cerr << "test_poll: ok\n";
    co_return;
}

// TEST: clear() makes loop() exit although timers, keepalives, and driver
// guards are outstanding, and destroys the coroutines that were waiting
cot::task<> test_clear_destroys_coroutines() {
    // runs synchronously, before the harness's loop()
    int resumed = 0;
    auto sleeper = [&](std::shared_ptr<int>) -> cot::task<> {
        cot::driver_guard guard;
        co_await cot::after(1h);
        ++resumed;
    };
    auto frame = std::make_shared<int>(0);
    sleeper(frame).detach();
    sleeper(frame).detach();
    cot::keepalive(cot::event());
    assert(frame.use_count() == 3);

    cot::clear();
    cot::loop();
    assert(resumed == 0 && frame.use_count() == 1);
    assert(cot::driver::current->empty());

    // the driver is usable afterwards
    co_await cot::after(1s);
    std::cerr << "test_clear_destroys_coroutines: ok\n";
}

// TEST: a coroutine suspended on an event the driver doesn't know about
// survives clear() and reset(), but is unwound rather than resumed if the
// event triggers afterwards
cot::task<> test_clear_stale_waiter() {
    // runs synchronously, before the harness's loop()
    struct mark_unwound {
        bool& unwound;
        ~mark_unwound() {
            unwound = true;
        }
    };
    for (int variant = 0; variant != 4; ++variant) {
        cot::event e;
        bool resumed = false, unwound = false;
        auto waiter = [&]() -> cot::task<> {
            mark_unwound mark{unwound};
            if (variant < 2) {
                co_await e;
            } else {
                co_await cot::any(e, cot::event());
            }
            resumed = true;
        };
        auto t = waiter();
        cot::loop();
        if (variant % 2 == 0) {
            cot::clear();
            cot::loop();
        } else {
            cot::reset();
        }
        assert(!t.done() && !unwound);
        e.trigger();
        cot::loop();
        assert(t.done() && unwound && !resumed);
    }

    // a waiter that suspends after the clear resumes normally
    cot::event e;
    bool resumed = false;
    auto waiter = [&]() -> cot::task<> {
        co_await e;
        resumed = true;
    };
    auto t = waiter();
    e.trigger();
    cot::loop();
    assert(t.done() && resumed);

    co_await cot::after(1s);
    std::cerr << "test_clear_stale_waiter: ok\n";
}

// TEST: reset() keeps the thread's driver object, so a driver_guard that
// outlives reset() can be destroyed or assigned, and no longer counts
cot::task<> test_reset_driver_guard() {
    // runs synchronously, before the harness's loop()
    auto drv = cot::driver::current.get();
    auto g = std::make_unique<cot::driver_guard>();
    assert(!drv->empty());
    cot::reset();
    assert(cot::driver::current.get() == drv && drv->empty());
    g.reset();
    assert(drv->empty());

    // likewise a guard moved from before the reset
    cot::driver_guard g1;
    cot::driver_guard g2(std::move(g1));
    cot::reset();
    assert(drv->empty());
    {
        cot::driver_guard g3;           // a new guard counts
        assert(!drv->empty());
        g1 = std::move(g2);             // `g1` is now the stale guard
        g1 = std::move(g2);             // dropping it doesn't uncount `g3`
        assert(!drv->empty());
    }
    assert(drv->empty());
    co_await cot::after(1s);
    std::cerr << "test_reset_driver_guard: ok\n";
}

// TEST: `co_await m` locks like `co_await m.lock()`; waiters acquire the
// mutex in the order they asked; try_lock() and the try_to_lock tag acquire
// a free mutex and fail on a held one
cot::task<> test_mutex_fifo() {
    cot::mutex m;
    std::vector<int> ops;
    auto plain = [&](int id) -> cot::task<> {
        cot::unique_lock guard = co_await m;
        ops.push_back(id);
        co_await cot::after(1s);
        ops.push_back(-id);
        guard.unlock();
    };
    auto guarded = [&](int id) -> cot::task<> {
        cot::unique_lock guard(co_await m);
        assert(guard.owns_lock());
        ops.push_back(id);
        co_await cot::after(1s);
        ops.push_back(-id);
    };

    assert(m.try_lock());               // free
    assert(!m.try_lock());              // held
    auto t1 = plain(1), t2 = guarded(2), t3 = plain(3), t4 = guarded(4);
    co_await cot::after(1s);
    assert(ops.empty());
    m.unlock();
    co_await cot::after(10s);
    assert((ops == std::vector<int>{1, -1, 2, -2, 3, -3, 4, -4}));

    {
        cot::unique_lock guard(m, std::try_to_lock);
        assert(guard.owns_lock() && guard);
        cot::unique_lock guard2(m, std::try_to_lock);
        assert(!guard2.owns_lock() && !guard2);
    }
    assert(m.try_lock());               // `guard` unlocked it
    m.unlock();
    std::cerr << "test_mutex_fifo: ok\n";
}

// TEST: shared access. try_lock_shared() succeeds unless the mutex is held
// exclusively. lock_shared() proceeds right away when the mutex is held in
// shared mode and no exclusive request is waiting, but waits behind an
// exclusive request that is already enqueued.
cot::task<> test_mutex_shared_access() {
    cot::mutex m;
    std::vector<int> ops;
    auto reader = [&](int id) -> cot::task<> {
        cot::shared_lock guard(co_await m.lock_shared());
        ops.push_back(id);
    };
    auto writer = [&](int id) -> cot::task<> {
        cot::unique_lock guard(co_await m.lock());
        ops.push_back(id);
    };

    assert(m.try_lock_shared());        // free
    assert(m.try_lock_shared());        // shared with the first
    assert(!m.try_lock());

    // no exclusive request is waiting
    auto r1 = reader(1);
    assert(r1.done() && ops.size() == 1);

    // an exclusive request is waiting
    auto w2 = writer(2);
    auto r3 = reader(3);
    assert(!w2.done() && !r3.done());
    m.unlock_shared();
    assert(!w2.done() && !r3.done());   // one shared lock remains
    m.unlock_shared();
    co_await cot::after(1s);
    assert((ops == std::vector<int>{1, 2, 3}));

    assert(m.try_lock());
    assert(!m.try_lock_shared());       // held exclusively
    m.unlock();
    std::cerr << "test_mutex_shared_access: ok\n";
}

// TEST: `cot::race` adds a timeout to a lock guard's lock attempt, as
// `cot::first` does. If the timeout fires first, the guard doesn't own the
// mutex and its request leaves the mutex's queue.
cot::task<> test_lock_guard_race_timeout() {
    cot::mutex m;
    cot::unique_lock holder(co_await m);
    cot::unique_lock guard(m, std::defer_lock);
    auto start = cot::now();
    co_await cot::race(guard.lock(), cot::after(1s));
    assert(!guard.owns_lock());         // timed out
    assert(cot::now() - start >= 1s);
    holder.unlock();
    assert(m.try_lock());               // the dead request wasn't granted
    m.unlock();

    // a contended request that is granted before the timeout
    auto brief_holder = [&]() -> cot::task<> {
        cot::unique_lock h(co_await m);
        co_await cot::after(500ms);
    };
    auto ht = brief_holder();
    start = cot::now();
    co_await cot::race(guard.lock(), cot::after(1s));
    assert(guard.owns_lock() && ht.done());
    assert(cot::now() - start < 1s);
    std::cerr << "test_lock_guard_race_timeout: ok\n";
}

// TEST: `cot::attempt` on a mutex or lock guard waits for the mutex until an
// event triggers. The guard it returns owns the mutex only if the mutex was
// acquired first; a guard that gave up has left the mutex's queue. A guard
// must be passed by value.
template <typename G>
concept lock_attemptable = requires (G g) {
    cot::attempt(std::forward<G>(g), cot::event());
};
static_assert(lock_attemptable<cot::unique_lock> && lock_attemptable<cot::shared_lock>);
static_assert(!lock_attemptable<cot::unique_lock&> && !lock_attemptable<cot::shared_lock&>);
cot::task<> test_mutex_attempt() {
    cot::mutex m;
    auto unlocked = [&] {
        bool ok = m.try_lock();
        if (ok) {
            m.unlock();
        }
        return ok;
    };

    // a free mutex is acquired at once, whatever form the lock takes
    {
        cot::unique_lock g = co_await cot::attempt(m, cot::after(1s));
        assert(g.owns_lock() && g.mutex() == &m);
    }
    assert(unlocked());
    {
        auto g = co_await cot::attempt(m.lock(), cot::after(1s));
        assert(g.owns_lock());
    }
    {
        cot::shared_lock g = co_await cot::attempt(m.lock_shared(), cot::after(1s));
        assert(g.owns_lock() && m.try_lock_shared());
        m.unlock_shared();
    }
    {
        auto g = co_await cot::attempt(cot::unique_lock(m, std::defer_lock), cot::after(1s));
        assert(g.owns_lock());
        // a guard that already owns the mutex comes straight back
        g = co_await cot::attempt(std::move(g), cot::event());
        assert(g.owns_lock());
    }
    assert(unlocked());

    // contended, and granted before the timeout
    {
        cot::unique_lock holder(co_await m.lock());
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(500ms);
            holder.unlock();
        };
        unlocker().detach();
        auto start = cot::now();
        auto g = co_await cot::attempt(m, cot::after(1s));
        assert(g.owns_lock() && cot::now() - start < 1s);
    }
    assert(unlocked());

    // contended, and timed out: the guard still names the mutex, but is out
    // of line, so a later unlock does not grant it the mutex
    {
        cot::unique_lock holder(co_await m.lock());
        auto start = cot::now();
        auto g = co_await cot::attempt(m, cot::after(1s));
        assert(!g.owns_lock() && !g && g.mutex() == &m);
        assert(cot::now() - start >= 1s);
        holder.unlock();
        assert(!g.owns_lock() && unlocked());

        // the guard can try again
        cot::unique_lock holder2(co_await m.lock());
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(500ms);
            holder2.unlock();
        };
        unlocker().detach();
        g = co_await cot::attempt(std::move(g), cot::after(10s));
        assert(g.owns_lock());
    }
    assert(unlocked());

    // an event that has already triggered makes attempt() a try-lock
    {
        cot::event done;
        done.trigger();
        cot::unique_lock holder(co_await m.lock());
        auto g = co_await cot::attempt(m, done);
        assert(!g.owns_lock());
        holder.unlock();
        g = co_await cot::attempt(std::move(g), done);
        assert(g.owns_lock());
    }
    assert(unlocked());

    // the task can be stored and awaited later
    {
        cot::unique_lock holder(co_await m.lock());
        auto t = cot::attempt(m.lock(), cot::after(10s));
        co_await cot::after(1s);
        holder.unlock();
        auto g = co_await t;
        assert(g.owns_lock());
    }
    assert(unlocked());

    // destroying the task gives up its request, or its lock
    {
        cot::unique_lock holder(co_await m.lock());
        {
            auto t = cot::attempt(m, cot::after(10s));
            co_await cot::after(1s);
        }
        holder.unlock();
        assert(unlocked());
    }
    assert(m.try_lock());
    {
        auto t = cot::attempt(m.lock_shared(), cot::after(10s));
        m.unlock();                     // grants the request...
    }                                   // ...and the task is destroyed before it runs
    assert(unlocked());

    // an event and the grant in the same tick: the guard owns the mutex
    {
        cot::event ev;
        auto holder = [&]() -> cot::task<> {
            cot::unique_lock h(co_await m.lock());
            co_await cot::after(1s);
            ev.trigger();               // wakes the attempt...
        };                              // ...then `h` unlocks, granting the request
        auto ht = holder();
        auto g = co_await cot::attempt(m, ev);
        assert(g.owns_lock() && ht.done());
    }
    assert(unlocked());

    // a guard with no mutex
    bool caught = false;
    try {
        (void) co_await cot::attempt(cot::unique_lock(), cot::after(1s));
    } catch (const std::system_error& e) {
        caught = e.code() == std::errc::operation_not_permitted;
    }
    assert(caught);
    std::cerr << "test_mutex_attempt: ok\n";
}

// TEST: a guard from `m.lock()` that is not awaited holds a place in line.
// It owns the mutex once its turn comes, and `co_await std::move(guard)`
// waits for that. Destroying it, releasing it, or assigning over it gives up
// the place.
cot::task<> test_lock_guard_in_line() {
    cot::mutex m;
    auto unlocked = [&] {
        bool ok = m.try_lock();
        if (ok) {
            m.unlock();
        }
        return ok;
    };
    auto fails = [](std::errc code, auto f) {
        try {
            f();
        } catch (const std::system_error& e) {
            return e.code() == code;
        }
        return false;
    };

    // a discarded `co_await m.lock()` unlocks at once
    (void) co_await m.lock();
    assert(unlocked());
    (void) co_await m.lock_shared();
    assert(unlocked());

    // guards take the mutex in the order they asked, awaited or not
    {
        cot::unique_lock holder(co_await m.lock());
        cot::unique_lock g1 = m.lock(), g2 = m.lock();
        assert(!g1.owns_lock() && !g2.owns_lock() && g2.mutex() == &m);
        holder.unlock();
        assert(g1.owns_lock() && !g2.owns_lock());
        // a guard that is in line cannot ask again, and cannot unlock
        assert(fails(std::errc::resource_deadlock_would_occur, [&] { (void) g2.lock(); }));
        assert(fails(std::errc::resource_deadlock_would_occur, [&] { (void) g2.try_lock(); }));
        assert(fails(std::errc::operation_not_permitted, [&] { g2.unlock(); }));
        g1.unlock();
        assert(g2.owns_lock());         // it kept its place
    }
    assert(unlocked());

    // `co_await std::move(guard)` waits for the place the guard already has
    {
        cot::unique_lock holder(co_await m.lock());
        cot::unique_lock g1 = m.lock();
        bool got2 = false;
        auto second = [&]() -> cot::task<> {
            cot::unique_lock g2(co_await m.lock());
            got2 = true;
        };
        auto t2 = second();             // in line behind `g1`
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(1s);
            holder.unlock();
        };
        unlocker().detach();
        g1 = co_await std::move(g1);
        assert(g1.owns_lock() && !got2);
        g1.unlock();
        co_await cot::asap();
        assert(got2);
    }
    assert(unlocked());

    // a guard that is not in line gets in line when awaited
    {
        cot::unique_lock holder(co_await m.lock());
        auto unlocker = [&]() -> cot::task<> {
            co_await cot::after(1s);
            holder.unlock();
        };
        unlocker().detach();
        cot::unique_lock g = co_await cot::unique_lock(m, std::defer_lock);
        assert(g.owns_lock() && !holder.owns_lock());
    }
    {
        cot::shared_lock g = co_await cot::shared_lock(m, std::defer_lock);
        assert(g.owns_lock());
    }
    assert(unlocked());

    // giving up a place: destroyed, released, or assigned over
    {
        cot::unique_lock holder(co_await m.lock());
        {
            cot::unique_lock g = m.lock();
        }
        cot::unique_lock g = m.lock();
        assert(g.release() == &m && g.mutex() == nullptr);
        g = m.lock();
        g = cot::unique_lock(m, std::defer_lock);
        holder.unlock();
        assert(!g.owns_lock() && unlocked());
    }

    // a guard released after its request was granted leaves the mutex locked
    {
        cot::unique_lock holder(co_await m.lock());
        cot::shared_lock g = m.lock_shared();
        holder.unlock();
        assert(g.release() == &m);
        assert(!unlocked());
        m.unlock_shared();
        assert(unlocked());
    }

    // when a guard lets go of its place, its event triggers without a
    // grant, so nothing is left waiting on it; the mutex is not left locked
    {
        cot::unique_lock holder(co_await m.lock());
        cot::event e1, e2;
        {
            cot::unique_lock g(m, std::defer_lock);
            e1 = g.lock();
            e2 = e1;
            assert(!e1.triggered());
        }
        assert(e1.triggered() && e2.triggered() && holder.owns_lock());
        cot::unique_lock g(m, std::defer_lock);
        e1 = g.lock();
        assert(!e1.triggered());
        assert(g.release() == &m && e1.triggered() && holder.owns_lock());
        holder.unlock();
        assert(unlocked());
    }

    // an abandoned exclusive request stops blocking the shared waiter behind
    // it as soon as its guard notices
    {
        cot::shared_lock holder(co_await m.lock_shared());
        cot::unique_lock g(m, std::defer_lock);
        cot::shared_lock behind;
        {
            cot::event e = g.lock();    // exclusive: waits for `holder`
            behind = m.lock_shared();   // compatible with `holder`, but behind `g`
            assert(!e.triggered() && !behind.owns_lock());
        }                               // `g`'s attempt is over
        assert(!g.owns_lock());         // `g` notices and leaves the line
        assert(behind.owns_lock());
    }
    assert(unlocked());

    std::cerr << "test_lock_guard_in_line: ok\n";
}

// TEST: user flags belong to the user only on plain events. The library keeps
// its own state in the flags of a mutex request, so those cannot be set.
// TEST: Triggering a lock request’s event by hand wakes whoever waits on the
// event but grants nothing. Only the mutex’s own trigger makes a guard own
// the lock, so the mutex stays consistent.
cot::task<> test_lock_request_hand_trigger() {
    cot::mutex m;
    cot::unique_lock holder(co_await m.lock());

    // the guard does not own the lock, and it leaves the line
    cot::unique_lock g(m, std::defer_lock);
    cot::event request = g.lock();
    assert(request.trigger());
    assert(request.triggered() && !g.owns_lock() && holder.owns_lock());
    holder.unlock();
    assert(!g.owns_lock());
    assert(m.try_lock());
    m.unlock();

    // the guard can ask again
    co_await g.lock();
    assert(g.owns_lock());
    g.unlock();

    // a coroutine waiting on the event wakes without the lock
    holder = co_await m.lock();
    bool woke = false, owned = true;
    auto waiter = [&]() -> cot::task<> {
        cot::unique_lock wg(m, std::defer_lock);
        request = wg.lock();
        co_await request;
        woke = true;
        owned = wg.owns_lock();
    };
    auto wt = waiter();
    co_await cot::after(1s);
    assert(!woke);
    request.trigger();
    co_await cot::after(1s);
    assert(woke && !owned && holder.owns_lock());
    holder.unlock();

    // `attempt` and `co_await` on such a guard get in line afresh
    holder = co_await m.lock();
    request = g.lock();
    request.trigger();
    g = co_await cot::attempt(std::move(g), cot::after(1s));
    assert(!g.owns_lock() && holder.owns_lock());
    holder.unlock();
    request = g.lock();
    assert(g.owns_lock());              // free mutex: owned at once
    g.unlock();

    // a hand-triggered request at the head of the line gives way once its
    // guard notices
    cot::shared_lock reader(co_await m.lock_shared());
    cot::unique_lock writer(m, std::defer_lock);
    request = writer.lock();
    cot::shared_lock reader2 = m.lock_shared();     // in line behind `writer`
    assert(!reader2.owns_lock());
    request.trigger();
    assert(!writer.owns_lock());
    assert(reader2.owns_lock());

    std::cerr << "test_lock_request_hand_trigger: ok\n";
}

cot::task<> test_event_user_flags() {
    auto denied = [](auto f) {
        try {
            f();
        } catch (const std::system_error& e) {
            return e.code() == std::errc::operation_not_permitted;
        }
        return false;
    };

    cot::event e;
    assert(e.user_flags() == 0);
    e.set_user_flags(5);
    assert(e.user_flags() == 5);
    e.set_user_flags(15);               // there are four user flags
    assert(denied([&] { e.set_user_flags(16); }));
    e.trigger();
    assert(e.user_flags() == 15);

    cot::mutex m;
    cot::unique_lock holder(co_await m.lock());
    cot::shared_lock g(m, std::defer_lock);
    cot::event request = g.lock();
    assert(denied([&] { request.set_user_flags(0); }));
    holder.unlock();
    assert(request.triggered() && g.owns_lock());
    assert(!request.trigger());         // already triggered: no effect
    assert(m.try_lock_shared());        // granted as a shared lock
    m.unlock_shared();

    std::cerr << "test_event_user_flags: ok\n";
}

int main(int argc, char* argv[]) {
    unsigned ran = 0;

    auto run = [&](const char* name, auto fn) {
        bool found = argc == 1;
        for (int argi = 1; !found && argi < argc; ++argi) {
            found = strcmp(name, argv[argi]) == 0;
        }
        if (!found) {
            return;
        }
        ++ran;
        std::cerr << "=== " << name << " ===\n";
        cot::reset();
        soft_assert_failed = false;
        auto t = fn();
        cot::loop();
        assert(t.done() && !test_incomplete && "test did not complete");
        t.promise_ptr()->result();      // rethrow if the test threw
    };

    run("original", []() -> cot::task<> {
        f().detach();
        g().detach();
        co_return;
    });
    run("sync", test_sync);
    run("exception", test_exception);
    run("chain", test_chain);
    run("any_cleanup", test_any_cleanup);
    run("all_multi", test_all_multi);
    run("nested", test_nested_combinators);
    run("await_void", test_await_void);
    run("racers", test_racers);
    run("any_all_asap", test_any_all_asap);
    run("move_only", test_move_only);
    run("attempt_success", test_attempt_success);
    run("attempt_cancelled", test_attempt_cancelled);
    run("attempt_already_done", test_attempt_already_done);
    run("attempt_early_destroy", test_attempt_early_destroy);
    run("attempt_nested", test_attempt_nested);
    run("attempt_optional_success", test_attempt_optional_success);
    run("attempt_optional_cancelled", test_attempt_optional_cancelled);
    run("attempt_optional_inner_nullopt", test_attempt_optional_inner_nullopt);
    run("lazy_await", test_lazy_await);
    run("lazy_completion", test_lazy_completion);
    run("lazy_attempt", test_lazy_attempt);
    run("lazy_internal_timeout", test_lazy_internal_timeout);
    run("nonlazy", test_nonlazy);
    run("delayed_interest", test_delayed_interest);
    run("prestarted_any", test_prestarted_any);
    run("interest_and_nested", test_interest_and_nested);
    run("interest_event", test_interest_event);
    run("explicit_trigger_quorum", test_explicit_trigger_quorum);
    run("shared_quorum_member", test_shared_quorum_member);
    run("event_many_waiters", test_event_many_waiters);
    run("same_time_order", test_same_time_order);
    run("multi_interest", test_multi_interest);
    run("nested_interest_propagation", test_nested_interest_propagation);
    run("stored_event_triggers", test_stored_event_triggers);
    run("timer_heap_cull", test_timer_heap_cull);
    run("any_default_event", test_any_default_event);
    run("duplicate_event_in_quorum", test_duplicate_event_in_quorum);
    run("keepalive", test_keepalive);
    run("keepalive_triggered", test_keepalive_triggered);
    run("mutex", test_mutex);
    run("mutex_cancellation", test_mutex_cancellation);
    run("cancel_excl_waiter", test_mutex_cancel_excl_waiter);
    run("cancel_excl_waiter_2shared", test_mutex_cancel_excl_waiter_2shared);
    run("unique_lock", test_unique_lock);
    run("unique_lock_move", test_unique_lock_move);
    run("shared_lock", test_shared_lock);
    run("shared_lock_move", test_shared_lock_move);
    run("lock_errors", test_lock_errors);
    run("lock_guard_combinators", test_lock_guard_combinators);
    run("unique_lock_first_race", test_unique_lock_first_race);
    run("mutex_waiter_destroyed", test_mutex_waiter_destroyed);
    run("lock_guard_timeout", test_lock_guard_timeout);
    run("first", test_first);
    run("first_immediate", test_first_immediate);
    run("first_last_wins", test_first_last_wins);
    run("first_void_wins", test_first_void_wins);
    run("first_nonvoid_beats_void", test_first_nonvoid_beats_void);
    run("first_void_immediate", test_first_void_immediate);
    run("race", test_race);
    run("race_immediate", test_race_immediate);
    run("race_last_wins", test_race_last_wins);
    run("race_single", test_race_single);
    run("race_zero", test_race_zero);
    run("first_zero", test_first_zero);
    run("interest_after_await", test_interest_after_await);
    run("lock_moved_while_pending", test_lock_moved_while_pending);
    run("small_vector_self_push", test_small_vector_self_push);
    run("at_past_deadline", test_at_past_deadline);
    run("after_zero_yields", test_after_zero_yields);
    run("time_never_backwards", test_time_never_backwards);
    run("asap_over_quota", test_asap_over_quota);
    run("guard_outlives_clear", test_guard_outlives_clear);
    run("any_const_event", test_any_const_event);
    run("race_single_lvalue", test_race_single_lvalue);
    run("start_before_resolve", test_start_before_resolve);
    run("attempt_needs_resolve", test_attempt_needs_resolve);
    run("empty_task", test_empty_task);
    run("race_void", test_race_void);
    run("first_event_wins", test_first_event_wins);
    run("first_task_beats_event", test_first_task_beats_event);
    run("first_event_first_arg", test_first_event_first_arg);
    run("first_event_first_task_wins", test_first_event_first_task_wins);
    run("first_mixed_three", test_first_mixed_three);
    run("first_immediate_task_with_event", test_first_immediate_task_with_event);
    run("race_event_wins", test_race_event_wins);
    run("race_event_first_task_wins", test_race_event_first_task_wins);
    run("race_void_task_with_event", test_race_void_task_with_event);
    run("race_mixed_many", test_race_mixed_many);
    run("race_two_events", test_race_two_events);
    run("port_receive", test_port_receive);
    run("resolution_race", test_resolution_race);
    run("race_reference", test_race_reference);
    run("await_reference_destroyed", test_await_reference_destroyed);
    run("resolution_attempt", test_resolution_attempt);
    run("resolution_attempt_delayed", test_resolution_attempt_delayed);
    run("resolution_cancelled_before", test_resolution_cancelled_before);
    run("resolution_direct_await", test_resolution_direct_await);
    run("resolution_revocation", test_resolution_revocation);
    run("resolution_api", test_resolution_api);
    run("resolution_detach", test_resolution_detach);
    run("resolution_void", test_resolution_void);
    run("resolution_multiple", test_resolution_multiple);
    run("race_resolution_multiple", test_race_resolution_multiple);
    run("forward_no_resolve", test_forward_no_resolve);
    run("forward_already_done", test_forward_already_done);
    run("forward_attempt_cancelled", test_forward_attempt_cancelled);
    run("forward_attempt_success", test_forward_attempt_success);
    run("forward_plain_await", test_forward_plain_await);
    run("forward_then_normal_await", test_forward_then_normal_await);
    run("forward_triggers_resolution", test_forward_triggers_resolution);
    run("forward_resolution_no_active_awaiter", test_forward_resolution_no_active_awaiter);
    run("forward_resolution_event_before_link", test_forward_resolution_event_before_link);
    run("forward_multiple_resolve_points", test_forward_multiple_resolve_points);
    run("forward_stale_resolving", test_forward_stale_resolving);
    run("forward_revocation", test_forward_revocation);
    run("forward_api", test_forward_api);
    run("forward_deep_chain", test_forward_deep_chain);
    run("forward_deep_chain_resolution", test_forward_deep_chain_resolution);
    run("forward_deep_resolution_vs_destroy", test_forward_deep_resolution_vs_destroy);
    run("forward_all_resolution", test_forward_all_resolution);
    run("forward_void", test_forward_void);
    run("resolve_no_propagate_without_forward", test_resolve_no_propagate_without_forward);
    run("resolution_race_transparent", test_resolution_race_transparent);
    run("resolution_race_forwards_immediate", test_resolution_race_forwards_immediate);
    run("resolution_race_forwards_immediate_2", test_resolution_race_forwards_immediate_2);
    run("resolution_race_transparent_delayed", test_resolution_race_transparent_delayed);
    run("resolution_race_forwards", test_resolution_race_forwards);
    run("forward_plain_await_with_resolve", test_forward_plain_await_with_resolve);
    run("forward_first_delayed", test_forward_first_delayed);
    run("forward_deep_chain_delayed", test_forward_deep_chain_delayed);
    run("forward_exception", test_forward_exception);
    run("forward_detach", test_forward_detach);
    run("event_order", test_event_order);
    run("event_copies_arm", test_event_copies_arm);
    run("virtual_clock", test_virtual_clock);
    run("task_lifetime", test_task_lifetime);
    run("combinator_task_lifetime", test_combinator_task_lifetime);
    run("combinator_types", test_combinator_types);
    run("poll", test_poll);
    run("clear_destroys_coroutines", test_clear_destroys_coroutines);
    run("clear_stale_waiter", test_clear_stale_waiter);
    run("reset_driver_guard", test_reset_driver_guard);
    run("mutex_fifo", test_mutex_fifo);
    run("mutex_shared_access", test_mutex_shared_access);
    run("lock_guard_race_timeout", test_lock_guard_race_timeout);
    run("mutex_attempt", test_mutex_attempt);
    run("lock_guard_in_line", test_lock_guard_in_line);
    run("lock_request_hand_trigger", test_lock_request_hand_trigger);
    run("event_user_flags", test_event_user_flags);

    if (ran == 0) {
        std::print(std::cerr, "No matching tests\n");
        exit(1);
    } else {
        std::print(std::cerr, "*** done ***\n");
        exit(0);
    }
}
