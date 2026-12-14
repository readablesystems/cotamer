#include "cotamer/cotamer.hh"
#include <atomic>
#include <cassert>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <optional>
#include <thread>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace cot = cotamer;


// TEST: Cross-thread trigger — thread B triggers an event owned by thread A,
// coroutine resumes on thread A.
void test_cross_thread_trigger() {
    std::atomic<int> phase{0};
    std::thread::id resumed_thread;
    cot::event* ev_ptr = nullptr;

    std::thread thread_a([&] {
        cot::event ev;
        ev_ptr = &ev;

        auto fn = [&]() -> cot::task<> {
            co_await ev;
            resumed_thread = std::this_thread::get_id();
        };
        auto t = fn();

        phase.store(1, std::memory_order_release);

        while (phase.load(std::memory_order_acquire) < 2) {
            std::this_thread::yield();
        }

        cot::loop();

        assert(t.done() && "coroutine should have completed");
        assert(resumed_thread == std::this_thread::get_id()
               && "coroutine should have resumed on thread A");
    });

    std::thread thread_b([&] {
        while (phase.load(std::memory_order_acquire) < 1) {
            std::this_thread::yield();
        }

        ev_ptr->trigger();

        phase.store(2, std::memory_order_release);
    });

    thread_a.join();
    thread_b.join();

    std::cerr << "cross_thread_trigger: ok\n";
}


// TEST: Cross-thread trigger through an any() combinator.
void test_cross_thread_any() {
    std::atomic<int> phase{0};
    std::thread::id resumed_thread;
    cot::event* ev_ptr = nullptr;

    std::thread thread_a([&] {
        cot::event ev;
        ev_ptr = &ev;

        auto fn = [&]() -> cot::task<> {
            co_await cot::any(ev, cot::after(std::chrono::hours(1000)));
            resumed_thread = std::this_thread::get_id();
        };
        auto t = fn();

        phase.store(1, std::memory_order_release);

        while (phase.load(std::memory_order_acquire) < 2) {
            std::this_thread::yield();
        }

        cot::loop();

        assert(t.done() && "coroutine should have completed");
        assert(resumed_thread == std::this_thread::get_id()
               && "coroutine should have resumed on thread A");
    });

    std::thread thread_b([&] {
        while (phase.load(std::memory_order_acquire) < 1) {
            std::this_thread::yield();
        }

        ev_ptr->trigger();

        phase.store(2, std::memory_order_release);
    });

    thread_a.join();
    thread_b.join();

    std::cerr << "cross_thread_any: ok\n";
}


// TEST: Multiple cross-thread triggers — thread B triggers several events.
void test_cross_thread_multi() {
    constexpr int N = 10;
    std::atomic<int> phase{0};
    int resume_count = 0;
    std::thread::id a_id;
    cot::event* evs[N];

    std::thread thread_a([&] {
        a_id = std::this_thread::get_id();
        cot::event events[N];
        std::optional<cot::task<>> tasks[N];

        auto fn = [&](int i) -> cot::task<> {
            co_await events[i];
            assert(std::this_thread::get_id() == a_id);
            ++resume_count;
        };
        for (int i = 0; i < N; ++i) {
            evs[i] = &events[i];
            tasks[i] = fn(i);
        }

        phase.store(1, std::memory_order_release);

        while (phase.load(std::memory_order_acquire) < 2) {
            std::this_thread::yield();
        }

        cot::loop();

        for (int i = 0; i < N; ++i) {
            assert(tasks[i]->done());
        }
        assert(resume_count == N);
    });

    std::thread thread_b([&] {
        while (phase.load(std::memory_order_acquire) < 1) {
            std::this_thread::yield();
        }

        for (int i = 0; i < N; ++i) {
            evs[i]->trigger();
        }

        phase.store(2, std::memory_order_release);
    });

    thread_a.join();
    thread_b.join();

    std::cerr << "cross_thread_multi: ok\n";
}


// TEST: Each thread runs its own independent driver.
void test_independent_drivers() {
    std::atomic<int> done_count{0};

    auto thread_fn = [&] {
        cot::event ev;
        int result = 0;

        auto fn = [&]() -> cot::task<> {
            co_await ev;
            result = 42;
        };
        auto t = fn();

        ev.trigger();
        cot::loop();

        assert(t.done());
        assert(result == 42);
        done_count.fetch_add(1);
    };

    std::thread t1(thread_fn);
    std::thread t2(thread_fn);
    std::thread t3(thread_fn);

    t1.join();
    t2.join();
    t3.join();

    assert(done_count.load() == 3);
    std::cerr << "independent_drivers: ok\n";
}


// TEST: Cross-thread trigger on an already-triggered event is a no-op.
void test_cross_thread_already_triggered() {
    std::atomic<int> phase{0};
    cot::event* ev_ptr = nullptr;

    std::thread thread_a([&] {
        cot::event ev;
        ev_ptr = &ev;

        ev.trigger();
        assert(ev.triggered());

        phase.store(1, std::memory_order_release);

        while (phase.load(std::memory_order_acquire) < 2) {
            std::this_thread::yield();
        }

        cot::loop();
    });

    std::thread thread_b([&] {
        while (phase.load(std::memory_order_acquire) < 1) {
            std::this_thread::yield();
        }

        ev_ptr->trigger();

        phase.store(2, std::memory_order_release);
    });

    thread_a.join();
    thread_b.join();

    std::cerr << "cross_thread_already_triggered: ok\n";
}


// --- Torture tests below ---


// TORTURE: 8 threads all triggering events on one driver, many rounds.
// Exercises high contention on the driver lock (remote_ready_).
void test_torture_hammer() {
    constexpr int NTHREADS = 8;
    constexpr int ROUNDS = 100;
    constexpr int EVENTS_PER_ROUND = 50;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        std::atomic<int> done_count{0};
        cot::event* ev_ptrs[EVENTS_PER_ROUND];
        std::atomic<int> resume_count{0};

        std::thread driver_thread([&] {
            cot::event events[EVENTS_PER_ROUND];
            std::optional<cot::task<>> tasks[EVENTS_PER_ROUND];

            auto fn = [&](int i) -> cot::task<> {
                co_await events[i];
                resume_count.fetch_add(1, std::memory_order_relaxed);
            };

            for (int i = 0; i < EVENTS_PER_ROUND; ++i) {
                ev_ptrs[i] = &events[i];
                tasks[i] = fn(i);
            }

            go.store(true, std::memory_order_release);

            // Wait for all triggers to finish
            while (done_count.load(std::memory_order_acquire) < NTHREADS) {
                std::this_thread::yield();
            }

            cot::loop();

            assert(resume_count.load() == EVENTS_PER_ROUND);
            for (int i = 0; i < EVENTS_PER_ROUND; ++i) {
                assert(tasks[i]->done());
            }
        });

        std::vector<std::thread> triggers;
        for (int t = 0; t < NTHREADS; ++t) {
            triggers.emplace_back([&, t] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (int i = t; i < EVENTS_PER_ROUND; i += NTHREADS) {
                    ev_ptrs[i]->trigger();
                }
                done_count.fetch_add(1, std::memory_order_release);
            });
        }

        driver_thread.join();
        for (auto& t : triggers) {
            t.join();
        }
    }

    std::cerr << "torture_hammer: ok\n";
}


// TORTURE: Multiple threads race to trigger the same event.
// Only one trigger has any effect; the rest hit the lock and see f_triggered.
void test_torture_same_event() {
    constexpr int NTHREADS = 8;
    constexpr int ROUNDS = 500;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        std::atomic<int> done_count{0};
        cot::event* ev_ptr = nullptr;
        int resume_count = 0;

        std::thread driver_thread([&] {
            cot::event ev;
            ev_ptr = &ev;

            auto fn = [&]() -> cot::task<> {
                co_await ev;
                ++resume_count;
            };
            auto t = fn();

            go.store(true, std::memory_order_release);

            while (done_count.load(std::memory_order_acquire) < NTHREADS) {
                std::this_thread::yield();
            }

            cot::loop();

            assert(t.done());
            assert(resume_count == 1);
        });

        std::vector<std::thread> triggers;
        for (int t = 0; t < NTHREADS; ++t) {
            triggers.emplace_back([&] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                ev_ptr->trigger();
                done_count.fetch_add(1, std::memory_order_release);
            });
        }

        driver_thread.join();
        for (auto& t : triggers) {
            t.join();
        }
    }

    std::cerr << "torture_same_event: ok\n";
}


// TORTURE: Each member of an all() quorum triggered from a different thread.
// Exercises trigger_member contention — multiple trigger_members racing on the
// quorum's lock, with exactly one reaching the quorum threshold.
void test_torture_quorum_race() {
    constexpr int NTHREADS = 4;
    constexpr int ROUNDS = 200;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        std::atomic<int> done_count{0};
        cot::event* ev_ptrs[NTHREADS];
        bool completed = false;

        std::thread driver_thread([&] {
            cot::event events[NTHREADS];
            for (int i = 0; i < NTHREADS; ++i) {
                ev_ptrs[i] = &events[i];
            }

            auto fn = [&]() -> cot::task<> {
                co_await cot::all(events[0], events[1], events[2], events[3]);
                completed = true;
            };
            auto t = fn();

            go.store(true, std::memory_order_release);

            while (done_count.load(std::memory_order_acquire) < NTHREADS) {
                std::this_thread::yield();
            }

            cot::loop();

            assert(t.done());
            assert(completed);
        });

        std::vector<std::thread> triggers;
        for (int i = 0; i < NTHREADS; ++i) {
            triggers.emplace_back([&, i] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                ev_ptrs[i]->trigger();
                done_count.fetch_add(1, std::memory_order_release);
            });
        }

        driver_thread.join();
        for (auto& t : triggers) {
            t.join();
        }
    }

    std::cerr << "torture_quorum_race: ok\n";
}


// TORTURE: Nested quorums with cross-thread triggers.
// any(all(e0, e1), all(e2, e3)) — four threads each trigger one event.
// The inner all() that completes first satisfies the outer any().
void test_torture_nested_quorum() {
    constexpr int ROUNDS = 20000;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        std::atomic<int> done_count{0};
        cot::event* ev_ptrs[4];
        bool completed = false;

        std::thread driver_thread([&] {
            cot::event e0, e1, e2, e3;
            ev_ptrs[0] = &e0;
            ev_ptrs[1] = &e1;
            ev_ptrs[2] = &e2;
            ev_ptrs[3] = &e3;

            auto fn = [&]() -> cot::task<> {
                co_await cot::any(cot::all(e0, e1), cot::all(e2, e3));
                completed = true;
            };
            auto t = fn();

            go.store(true, std::memory_order_release);

            while (done_count.load(std::memory_order_acquire) < 4) {
                std::this_thread::yield();
            }

            cot::loop();

            assert(t.done());
            assert(completed);
        });

        std::vector<std::thread> triggers;
        for (int i = 0; i < 4; ++i) {
            triggers.emplace_back([&, i] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                ev_ptrs[i]->trigger();
                done_count.fetch_add(1, std::memory_order_release);
            });
        }

        driver_thread.join();
        for (auto& t : triggers) {
            t.join();
        }
    }

    std::cerr << "torture_nested_quorum: ok\n";
}


// TORTURE: Bidirectional — two drivers, each triggers events on the other.
// Both loop concurrently, processing injected triggers.
void test_torture_bidirectional() {
    constexpr int ROUNDS = 200;
    constexpr int N = 10;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<int> phase{0};
        cot::event* a_evs[N];
        cot::event* b_evs[N];
        std::atomic<int> a_count{0};
        std::atomic<int> b_count{0};

        std::thread thread_a([&] {
            cot::event events[N];
            std::optional<cot::task<>> tasks[N];

            auto fn = [&](int i) -> cot::task<> {
                co_await events[i];
                a_count.fetch_add(1, std::memory_order_relaxed);
            };

            for (int i = 0; i < N; ++i) {
                a_evs[i] = &events[i];
                tasks[i] = fn(i);
            }

            // Wait for thread B to be ready too
            phase.fetch_add(1, std::memory_order_release);
            while (phase.load(std::memory_order_acquire) < 2) {
                std::this_thread::yield();
            }

            // Trigger B's events
            for (int i = 0; i < N; ++i) {
                b_evs[i]->trigger();
            }

            // Loop until our coroutines are all done
            while (a_count.load(std::memory_order_relaxed) < N) {
                cot::loop();
                std::this_thread::yield();
            }
            cot::loop();

            for (int i = 0; i < N; ++i) {
                assert(tasks[i]->done());
            }
        });

        std::thread thread_b([&] {
            cot::event events[N];
            std::optional<cot::task<>> tasks[N];

            auto fn = [&](int i) -> cot::task<> {
                co_await events[i];
                b_count.fetch_add(1, std::memory_order_relaxed);
            };

            for (int i = 0; i < N; ++i) {
                b_evs[i] = &events[i];
                tasks[i] = fn(i);
            }

            // Wait for thread A to be ready too
            phase.fetch_add(1, std::memory_order_release);
            while (phase.load(std::memory_order_acquire) < 2) {
                std::this_thread::yield();
            }

            // Trigger A's events
            for (int i = 0; i < N; ++i) {
                a_evs[i]->trigger();
            }

            // Loop until our coroutines are all done
            while (b_count.load(std::memory_order_relaxed) < N) {
                cot::loop();
                std::this_thread::yield();
            }
            cot::loop();

            for (int i = 0; i < N; ++i) {
                assert(tasks[i]->done());
            }
        });

        thread_a.join();
        thread_b.join();

        assert(a_count.load() == N);
        assert(b_count.load() == N);
    }

    std::cerr << "torture_bidirectional: ok\n";
}


// TORTURE: Triggers arrive while loop() is actively processing.
// The driver thread starts looping immediately; trigger threads fire events
// with random delays so injections arrive mid-loop.
void test_torture_inject_during_loop() {
    constexpr int NTHREADS = 4;
    constexpr int ROUNDS = 100;
    constexpr int EVENTS_PER_ROUND = 40;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        cot::event* ev_ptrs[EVENTS_PER_ROUND];
        std::atomic<int> resume_count{0};

        std::thread driver_thread([&] {
            cot::event events[EVENTS_PER_ROUND];
            std::optional<cot::task<>> tasks[EVENTS_PER_ROUND];

            auto fn = [&](int i) -> cot::task<> {
                co_await events[i];
                resume_count.fetch_add(1, std::memory_order_relaxed);
            };

            for (int i = 0; i < EVENTS_PER_ROUND; ++i) {
                ev_ptrs[i] = &events[i];
                tasks[i] = fn(i);
            }

            go.store(true, std::memory_order_release);

            // Loop repeatedly — triggers arrive concurrently
            while (resume_count.load(std::memory_order_relaxed) < EVENTS_PER_ROUND) {
                cot::loop();
                std::this_thread::yield();
            }
            cot::loop();

            for (int i = 0; i < EVENTS_PER_ROUND; ++i) {
                assert(tasks[i]->done());
            }
        });

        std::vector<std::thread> triggers;
        for (int t = 0; t < NTHREADS; ++t) {
            triggers.emplace_back([&, t] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (int i = t; i < EVENTS_PER_ROUND; i += NTHREADS) {
                    // Stagger triggers so they interleave with loop()
                    if (i % 3 == 0) {
                        std::this_thread::yield();
                    }
                    ev_ptrs[i]->trigger();
                }
            });
        }

        driver_thread.join();
        for (auto& t : triggers) {
            t.join();
        }
    }

    std::cerr << "torture_inject_during_loop: ok\n";
}


// TORTURE: any() quorum with many members, all triggered from different
// threads simultaneously. Only the first trigger satisfies the quorum;
// the rest race into trigger_member on an already-triggered quorum.
void test_torture_any_race() {
    constexpr int NTHREADS = 8;
    constexpr int ROUNDS = 200;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        std::atomic<int> done_count{0};
        cot::event* ev_ptrs[NTHREADS];
        bool completed = false;

        std::thread driver_thread([&] {
            cot::event events[NTHREADS];
            for (int i = 0; i < NTHREADS; ++i) {
                ev_ptrs[i] = &events[i];
            }

            auto fn = [&]() -> cot::task<> {
                co_await cot::any(events[0], events[1], events[2], events[3],
                                  events[4], events[5], events[6], events[7]);
                completed = true;
            };
            auto t = fn();

            go.store(true, std::memory_order_release);

            while (done_count.load(std::memory_order_acquire) < NTHREADS) {
                std::this_thread::yield();
            }

            cot::loop();

            assert(t.done());
            assert(completed);
        });

        std::vector<std::thread> triggers;
        for (int i = 0; i < NTHREADS; ++i) {
            triggers.emplace_back([&, i] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                ev_ptrs[i]->trigger();
                done_count.fetch_add(1, std::memory_order_release);
            });
        }

        driver_thread.join();
        for (auto& t : triggers) {
            t.join();
        }
    }

    std::cerr << "torture_any_race: ok\n";
}


// TEST: any() frees non-triggering members when the event handle drops.
void test_leak_any() {
    cot::event e0, e1, e2;
    auto* b0 = e0.handle().get();
    auto* b1 = e1.handle().get();
    auto* b2 = e2.handle().get();
    assert(b0->refcount_.load() == 1);
    assert(b1->refcount_.load() == 1);
    assert(b2->refcount_.load() == 1);

    {
        // any(e0, e1, e2) — quorum holds handles to all three
        cot::event q = cot::any(e0, e1, e2);
        assert(b0->refcount_.load() == 2);
        assert(b1->refcount_.load() == 2);
        assert(b2->refcount_.load() == 2);

        e0.trigger();
        // trigger_member removes e0 from members_, quorum fires
        // locked_trigger removes Q from e1/e2 listener lists but keeps members_
        assert(b0->refcount_.load() == 1);
        assert(b1->refcount_.load() == 1);
        assert(b2->refcount_.load() == 1);
    }
    // Q freed → members_ dropped → e1, e2 released
    assert(b0->refcount_.load() == 1);
    assert(b1->refcount_.load() == 1);
    assert(b2->refcount_.load() == 1);

    std::cerr << "leak_any: ok\n";
}


// TEST: nested any(all(), all()) frees entire non-triggering branch.
void test_leak_nested() {
    cot::event e0, e1, e2, e3;
    auto* b0 = e0.handle().get();
    auto* b1 = e1.handle().get();
    auto* b2 = e2.handle().get();
    auto* b3 = e3.handle().get();

    {
        cot::event q = cot::any(cot::all(e0, e1), cot::all(e2, e3));
        // e0,e1 held by Q_all01; e2,e3 held by Q_all23
        assert(b0->refcount_.load() == 2);
        assert(b1->refcount_.load() == 2);
        assert(b2->refcount_.load() == 2);
        assert(b3->refcount_.load() == 2);

        // Trigger the first all() branch
        e0.trigger();
        // Q_all01: trigger_member removes e0, not at quorum yet
        assert(b0->refcount_.load() == 1);
        assert(b1->refcount_.load() == 2); // still in Q_all01.members_

        e1.trigger();
        // Q_all01: trigger_member removes e1, quorum reached → locked_trigger
        // Q_all01 fires → Q_any.trigger_member → quorum reached → Q_any fires
        // Q_all01 is freed (removed from Q_any.members_ by trigger_member,
        // extra ref from locked_trigger dropped)
        assert(b0->refcount_.load() == 1);
        assert(b1->refcount_.load() == 1);
        // But Q_all23 still held by Q_any.members_ (non-triggering branch)
        assert(b2->refcount_.load() == 1);
        assert(b3->refcount_.load() == 1);
    }
    // Q_any freed → Q_all23 freed, but it is kept alive in e2, e3
    assert(b2->refcount_.load() == 1);
    assert(b3->refcount_.load() == 1);

    std::cerr << "leak_nested: ok\n";
}


// TEST: verify co_await any() releases promptly after loop().
void test_leak_await() {
    cot::event e0, e1;
    auto* b1 = e1.handle().get();

    auto fn = [&]() -> cot::task<> {
        co_await cot::any(e0, e1);
        // After resuming, the awaiter should be destroyed, dropping Q_any.
    };
    auto t = fn();

    assert(b1->refcount_.load() == 2); // user + Q_any.members_

    e0.trigger();
    // Q_any triggered, coroutine scheduled in ready_ queue
    // But awaiter not destroyed yet (coroutine hasn't resumed)
    assert(b1->refcount_.load() == 1);

    cot::loop();
    // Coroutine resumes → awaiter destroyed → Q_any freed → e1 released
    assert(t.done());
    assert(b1->refcount_.load() == 1);

    std::cerr << "leak_await: ok\n";
}


// TORTURE: Race between event_handle::~event_handle (destroy) and
// trigger_member on the same quorum. Thread A triggers member event `e`,
// Thread B drops the last explicit handle to the quorum. The dangerous
// interleaving: Thread B's fetch_sub reaches 0 and enters destroy(), but
// Thread A has already copied the quorum from `e`'s listener list and bumps
// refcount 0→1, triggers, releases (1→0), and deletes — then Thread B
// accesses freed memory in destroy().
void test_torture_destroy_trigger_race() {
    constexpr int ROUNDS = 5000;

    for (int round = 0; round < ROUNDS; ++round) {
        std::atomic<bool> go{false};
        cot::event e;
        // q holds the ONLY event_handle to the quorum (refcount=1).
        // any(e, after(1000h)) creates a quorum with quorum=1, two members.
        std::optional<cot::event> q(
            cot::any(e, cot::after(std::chrono::hours(1000))));

        std::thread thread_a([&] {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            // Triggers e → trigger_unlock copies quorum from e's listener list,
            // bumps quorum refcount, calls trigger_member.
            e.trigger();
        });

        std::thread thread_b([&] {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            // Drops the last explicit handle → refcount hits 0 → destroy().
            q.reset();
        });

        go.store(true, std::memory_order_release);

        thread_a.join();
        thread_b.join();
    }

    std::cerr << "torture_destroy_trigger_race: ok\n";
}


// TORTURE: Two threads drop their copies of an `any()` event while one of them
// triggers a member. No thread may write to the event after dropping its
// reference. (The window is a few instructions wide, so this stress test
// rarely catches a regression unless the window is widened by hand.)
void test_torture_quorum_deref_race() {
    struct shared_state {
        cot::event a, q1, q2;
        std::atomic<unsigned> go{0}, done{0};
        std::atomic<bool> stop{false};
        unsigned spin = 0;
    } s;

    std::thread t1([&] {
        for (unsigned i = 1; ; ++i) {
            while (s.go.load(std::memory_order_acquire) != i) {
                if (s.stop.load(std::memory_order_relaxed)) {
                    return;
                }
            }
            for (volatile unsigned k = 0; k < s.spin; k = k + 1) {
            }
            s.q1 = cot::event(nullptr);         // drop one copy
            s.done.fetch_add(1, std::memory_order_release);
        }
    });
    std::thread t2([&] {
        for (unsigned i = 1; ; ++i) {
            while (s.go.load(std::memory_order_acquire) != i) {
                if (s.stop.load(std::memory_order_relaxed)) {
                    return;
                }
            }
            s.a.trigger();                      // triggers the quorum
            s.q2 = cot::event(nullptr);         // drop the other copy
            s.done.fetch_add(1, std::memory_order_release);
        }
    });

    for (unsigned i = 1; i <= 20000; ++i) {
        cot::event b;
        s.a = cot::event();
        s.q1 = cot::any(s.a, b);
        s.q2 = s.q1;
        s.spin = i % 40;
        s.done.store(0, std::memory_order_relaxed);
        s.go.store(i, std::memory_order_release);
        while (s.done.load(std::memory_order_acquire) != 2) {
        }
    }
    s.stop = true;
    t1.join();
    t2.join();
    std::cerr << "torture_quorum_deref_race: ok\n";
}


// TORTURE: Mutex shared/exclusive contention across threads.
// Each thread runs coroutines that repeatedly lock the mutex (exclusive or
// shared), check mutual-exclusion invariants, then unlock. Exercises the
// latch spinlock, awoken_ handoff, waiter queue, and cross-thread event
// triggering (unlock on thread A triggers a waiter coroutine on thread B via
// remote_ready_).
void test_torture_mutex() {
    constexpr int NTHREADS = 4;
    constexpr int OPS_PER_THREAD = 500;

    cot::mutex m;
    std::atomic<int> active_exclusive{0};
    std::atomic<int> active_shared{0};
    std::atomic<int> violations{0};
    std::atomic<int> completed{0};

    auto thread_fn = [&](int) {
        auto worker = [&]() -> cot::task<> {
            for (int i = 0; i < OPS_PER_THREAD; ++i) {
                if (i % 3 == 0) {
                    cot::unique_lock guard(co_await m.lock());
                    int excl = active_exclusive.fetch_add(1) + 1;
                    int shared = active_shared.load();
                    if (excl != 1 || shared != 0) {
                        violations.fetch_add(1);
                    }
                    std::this_thread::yield();
                    active_exclusive.fetch_sub(1);
                    guard.unlock();
                } else {
                    cot::shared_lock guard(co_await m.lock_shared());
                    int excl = active_exclusive.load();
                    active_shared.fetch_add(1);
                    if (excl != 0) {
                        violations.fetch_add(1);
                    }
                    std::this_thread::yield();
                    active_shared.fetch_sub(1);
                    guard.unlock();
                }
            }
            completed.fetch_add(1);
        };
        auto t = worker();
        while (!t.done()) {
            cot::loop();
            std::this_thread::yield();
        }
    };

    std::vector<std::thread> threads;
    for (int i = 0; i < NTHREADS; ++i) {
        threads.emplace_back(thread_fn, i);
    }
    for (auto& t : threads) {
        t.join();
    }

    assert(completed.load() == NTHREADS);
    assert(violations.load() == 0 && "mutual exclusion violated");
    std::cerr << "torture_mutex: ok\n";
}


// TORTURE: Mutex with try_lock contention. Some threads use co_await lock(),
// others spin with try_lock/try_lock_shared. Verifies that the atomic fast
// paths (which bypass the latch and waiter queue) don't violate exclusion.
void test_torture_mutex_trylock() {
    constexpr int NTHREADS = 4;
    constexpr int OPS_PER_THREAD = 2000;

    cot::mutex m;
    std::atomic<int> active_exclusive{0};
    std::atomic<int> active_shared{0};
    std::atomic<int> violations{0};
    std::atomic<int> completed{0};
    std::atomic<bool> stop{false};

    // Half the threads use coroutine lock/unlock
    auto coro_thread_fn = [&](int) {
        auto worker = [&]() -> cot::task<> {
            for (int i = 0; i < OPS_PER_THREAD; ++i) {
                if (i % 3 == 0) {
                    cot::unique_lock guard(co_await m.lock());
                    int excl = active_exclusive.fetch_add(1) + 1;
                    int shared = active_shared.load();
                    if (excl != 1 || shared != 0) {
                        violations.fetch_add(1);
                    }
                    active_exclusive.fetch_sub(1);
                    guard.unlock();
                } else {
                    cot::shared_lock guard(co_await m.lock_shared());
                    int excl = active_exclusive.load();
                    active_shared.fetch_add(1);
                    if (excl != 0) {
                        violations.fetch_add(1);
                    }
                    active_shared.fetch_sub(1);
                    guard.unlock();
                }
            }
            completed.fetch_add(1);
        };
        auto t = worker();
        while (!t.done()) {
            cot::loop();
            std::this_thread::yield();
        }
    };

    // Other half use try_lock/try_lock_shared (no coroutine, no driver)
    auto trylock_thread_fn = [&](int) {
        int ops = 0;
        while (!stop.load(std::memory_order_relaxed) || ops < OPS_PER_THREAD) {
            if (ops % 3 == 0) {
                if (m.try_lock()) {
                    int excl = active_exclusive.fetch_add(1) + 1;
                    int shared = active_shared.load();
                    if (excl != 1 || shared != 0) {
                        violations.fetch_add(1);
                    }
                    active_exclusive.fetch_sub(1);
                    m.unlock();
                    ++ops;
                }
            } else {
                if (m.try_lock_shared()) {
                    int excl = active_exclusive.load();
                    active_shared.fetch_add(1);
                    if (excl != 0) {
                        violations.fetch_add(1);
                    }
                    active_shared.fetch_sub(1);
                    m.unlock_shared();
                    ++ops;
                }
            }
            std::this_thread::yield();
        }
        completed.fetch_add(1);
    };

    std::vector<std::thread> threads;
    for (int i = 0; i < NTHREADS / 2; ++i) {
        threads.emplace_back(coro_thread_fn, i);
    }
    for (int i = NTHREADS / 2; i < NTHREADS; ++i) {
        threads.emplace_back(trylock_thread_fn, i);
    }

    // Let coroutine threads finish, then signal try_lock threads
    for (int i = 0; i < NTHREADS / 2; ++i) {
        threads[i].join();
    }
    stop.store(true, std::memory_order_relaxed);
    for (int i = NTHREADS / 2; i < NTHREADS; ++i) {
        threads[i].join();
    }

    assert(completed.load() == NTHREADS);
    assert(violations.load() == 0 && "mutual exclusion violated");
    std::cerr << "torture_mutex_trylock: ok\n";
}


// TEST: event.empty() as a nearly-safe bail-out for background threads.
// A coroutine spawns a thread that holds a copy of an event. The thread
// sleeps, then checks notifier.empty() before writing to coroutine-frame
// locals. This tests the viability of using empty() to avoid dangling
// writes when a coroutine is destroyed before its background thread finishes.
// But note that TOCTTOU errors are still possible: after empty() is checked
// the coroutine could be destroyed.
void test_thread_event_empty() {
    // Case 1: coroutine stays alive — thread writes value, triggers event.
    {
        int value = 1;
        cot::event done;

        std::thread driver_thread([&] {
            auto fn = [&]() -> cot::task<> {
                cot::event notifier;
                cot::driver_guard guard;
                std::thread([&, notifier]() mutable {
                    usleep(100000);
                    if (notifier.empty()) return;
                    value = 2;
                    notifier.trigger();
                }).detach();
                co_await notifier;
            };
            auto t = fn();
            cot::loop();
            assert(t.done());
        });
        driver_thread.join();

        assert(value == 2 && "thread should have written value");
        std::cerr << "thread_event_empty (alive): ok\n";
    }

    // Case 2: coroutine destroyed before thread wakes — thread sees empty().
    {
        int value = 1;
        std::atomic<bool> thread_done{false};
        bool thread_skipped = false;

        {
            cot::event notifier;
            std::thread([&, notifier]() mutable {
                usleep(100000);
                if (notifier.empty()) {
                    thread_skipped = true;
                } else {
                    value = 2;
                    notifier.trigger();
                }
                thread_done.store(true, std::memory_order_release);
            }).detach();
            // notifier goes out of scope here — no coroutine ever awaited it
        }

        // Wait for the thread to finish
        while (!thread_done.load(std::memory_order_acquire)) {
            usleep(1000);
        }

        assert(value == 1 && "thread should NOT have written value");
        assert(thread_skipped && "thread should have seen empty()");
        std::cerr << "thread_event_empty (destroyed): ok\n";
    }

    std::cerr << "thread_event_empty: ok\n";
}


// TEST: a lock dropping its pending request while another thread unlocks
// the mutex (and so may grant that request) never leaves the mutex held
void test_lock_drop_vs_grant() {
    constexpr int ROUNDS = 100000;
    cot::mutex m;
    std::atomic<int> round{-1}, pending{-1}, dropped{-1};
    std::thread dropper([&] {
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            {
                cot::unique_lock g(m, std::defer_lock);
                auto me = g.lock();     // pending: main holds the mutex
                pending.store(r, std::memory_order_release);
            }                           // `g` drops the request (or unlocks)
            dropped.store(r, std::memory_order_release);
        }
    });
    int leaked = 0;
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        round.store(r, std::memory_order_release);
        while (pending.load(std::memory_order_acquire) != r) {
        }
        m.unlock();                     // races with the drop; may grant
        while (dropped.load(std::memory_order_acquire) != r) {
        }
        if (m.try_lock()) {
            m.unlock();
        } else {
            ++leaked;                   // held by nobody
            m.unlock();
        }
    }
    dropper.join();
    assert(leaked == 0 && "mutex left held by a dropped request");
    std::cerr << "lock_drop_vs_grant: ok\n";
}

// TEST: a coroutine waiting for a mutex is destroyed while another thread
// unlocks the mutex (and so may grant its request); the mutex is never left
// held
void test_waiter_destroy_vs_grant() {
    constexpr int ROUNDS = 100000;
    cot::mutex m;
    std::atomic<int> round{-1}, pending{-1}, go{-1}, dropped{-1};
    std::thread dropper([&] {
        auto waiter = [&](bool shared) -> cot::task<> {
            if (shared) {
                cot::shared_lock g(co_await m.lock_shared());
            } else {
                cot::unique_lock g(co_await m.lock());
            }
        };
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            {
                auto t = waiter(r % 2); // waits: main holds the mutex
                pending.store(r, std::memory_order_release);
                while (go.load(std::memory_order_acquire) != r) {
                }
            }                           // destroyed, maybe after the grant
            dropped.store(r, std::memory_order_release);
        }
    });
    int leaked = 0;
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        round.store(r, std::memory_order_release);
        while (pending.load(std::memory_order_acquire) != r) {
        }
        go.store(r, std::memory_order_release);
        m.unlock();                     // races with the destruction; may grant
        while (dropped.load(std::memory_order_acquire) != r) {
        }
        if (m.try_lock()) {
            m.unlock();
        } else {
            ++leaked;                   // held by nobody
            r % 2 ? m.unlock_shared() : m.unlock();
        }
    }
    dropper.join();
    assert(leaked == 0 && "mutex left held by a destroyed waiter");
    std::cerr << "waiter_destroy_vs_grant: ok\n";
}

// TEST: a lock guard's attempt is dropped (as after a timeout) while another
// thread unlocks the mutex. The guard may get the mutex or not; but once it
// reports that it does not own the mutex, it never owns it later, and it can
// ask again.
void test_guard_attempt_drop_vs_grant() {
    constexpr int ROUNDS = 100000;
    cot::mutex m;
    std::atomic<int> round{-1}, pending{-1}, checked{-1}, unlocked{-1}, finished{-1};
    std::atomic<bool> go{false};
    int late = 0;
    std::thread waiter([&] {
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            cot::unique_lock g(m, std::defer_lock);
            {
                auto me = g.lock();         // pending: main holds the mutex
                pending.store(r, std::memory_order_release);
                while (!go.load(std::memory_order_acquire)) {
                }
            }                               // attempt dropped (or granted)
            bool owned = g.owns_lock();
            checked.store(r, std::memory_order_release);
            while (unlocked.load(std::memory_order_acquire) != r) {
            }
            late += !owned && g.owns_lock();
            if (!g.owns_lock()) {
                // the mutex is free, so a new request is granted at once
                auto me = g.lock();
                assert(me.triggered() && g.owns_lock());
            }
            g.unlock();
            finished.store(r, std::memory_order_release);
        }
    });
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        go.store(false, std::memory_order_release);
        round.store(r, std::memory_order_release);
        while (pending.load(std::memory_order_acquire) != r) {
        }
        go.store(true, std::memory_order_release);
        m.unlock();                     // races with the drop
        while (checked.load(std::memory_order_acquire) != r) {
        }
        unlocked.store(r, std::memory_order_release);
        while (finished.load(std::memory_order_acquire) != r) {
        }
    }
    waiter.join();
    assert(late == 0 && "dropped attempt granted after owns_lock() said no");
    std::cerr << "guard_attempt_drop_vs_grant: ok\n";
}

// TEST: a lock guard asks for the mutex (`guard.lock()`) while another thread
// unlocks it. While the returned event is alive the request stays in line,
// so once the unlock has finished, the guard owns the mutex.
void test_lock_event_vs_unlock() {
    constexpr int ROUNDS = 200000;
    cot::mutex m;
    std::atomic<int> round{-1}, asked{-1}, unlocked{-1}, finished{-1};
    int lost = 0;
    std::thread waiter([&] {
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            cot::unique_lock g(m, std::defer_lock);
            cot::event e = g.lock();        // races with main's unlock
            asked.store(r, std::memory_order_release);
            while (unlocked.load(std::memory_order_acquire) != r) {
            }
            lost += !e.triggered() || !g.owns_lock();
            e = cot::event();
            if (g.owns_lock()) {
                g.unlock();
            }
            finished.store(r, std::memory_order_release);
        }
    });
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        round.store(r, std::memory_order_release);
        m.unlock();
        while (asked.load(std::memory_order_acquire) != r) {
        }
        unlocked.store(r, std::memory_order_release);
        while (finished.load(std::memory_order_acquire) != r) {
        }
    }
    waiter.join();
    assert(lost == 0 && "live lock request skipped by a concurrent unlock");
    std::cerr << "lock_event_vs_unlock: ok\n";
}

// TEST: a lock request’s event is triggered by hand while another thread
// unlocks the mutex. Only the mutex’s own trigger grants the lock, so
// afterward the guard owns the mutex exactly when the mutex is held. Rounds
// rotate between hand trigger first, unlock first, and a race.
void test_hand_trigger_vs_grant() {
    constexpr int ROUNDS = 200000;
    cot::mutex m;
    std::atomic<int> round{-1}, asked{-1}, go{-1}, unlocked{-1}, finished{-1};
    int wrong = 0, granted[3] = {0, 0, 0};
    std::thread waiter([&] {
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            cot::unique_lock g(m, std::defer_lock);
            cot::event e = g.lock();        // in line: main holds the mutex
            if (r % 3 == 0) {
                e.trigger();                // before main can unlock
            }
            asked.store(r, std::memory_order_release);
            // wait until main has unlocked, or is just about to
            auto& ready = r % 3 == 1 ? unlocked : go;
            while (ready.load(std::memory_order_acquire) != r) {
            }
            e.trigger();
            while (unlocked.load(std::memory_order_acquire) != r) {
            }
            bool owns = g.owns_lock();
            bool was_free = m.try_lock();
            if (was_free) {
                m.unlock();
            }
            wrong += owns == was_free;
            granted[r % 3] += owns;
            if (owns) {
                g.unlock();                 // before main starts the next round
            }
            finished.store(r, std::memory_order_release);
        }
    });
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        round.store(r, std::memory_order_release);
        while (asked.load(std::memory_order_acquire) != r) {
        }
        go.store(r, std::memory_order_release);
        m.unlock();
        unlocked.store(r, std::memory_order_release);
        while (finished.load(std::memory_order_acquire) != r) {
        }
    }
    waiter.join();
    assert(wrong == 0 && "guard and mutex disagree about a hand-triggered request");
    assert(granted[0] == 0 && "hand trigger granted the lock");
    assert(granted[1] == (ROUNDS + 1) / 3 && "grant lost to a later hand trigger");
    std::cerr << "hand_trigger_vs_grant: ok (" << granted[2] << " of " << ROUNDS / 3
              << " races granted)\n";
}

// TEST: a guard is awaited again while a second thread drops the last other
// copy of its `guard.lock()` event and a third unlocks the mutex. (This is
// outside the contract: a guard and the events its `lock()` returns belong
// to one thread.) The mutex might take the request for abandoned; the await
// must finish anyway, with or without the lock, rather than wait on a
// request the mutex has discarded.
void test_reawait_vs_drop_vs_unlock() {
    constexpr int ROUNDS = 50000;
    cot::mutex m;
    std::atomic<int> round{-1}, handed{-1}, dropped{-1}, unlocked{-1}, finished{-1};
    cot::event slot;                // the copy that the dropper thread drops
    int stuck = 0;
    std::thread waiter([&] {
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            cot::unique_lock g(m, std::defer_lock);
            slot = g.lock();        // in line: main holds the mutex
            handed.store(r, std::memory_order_release);
            auto reawait = [&]() -> cot::task<> {
                g = co_await std::move(g);
            };
            auto t = reawait();     // races with the drop and the unlock
            while (dropped.load(std::memory_order_acquire) != r
                   || unlocked.load(std::memory_order_acquire) != r) {
                cot::poll();
            }
            // the drop and the unlock are done; allow 1s for the wakeup
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            while (!t.done() && std::chrono::steady_clock::now() < deadline) {
                cot::poll();
            }
            stuck += !t.done();
            t = cot::task<>();      // a stuck await holds `g`: let go of it
            if (g.owns_lock()) {
                g.unlock();
            }
            finished.store(r, std::memory_order_release);
        }
    });
    std::thread dropper([&] {
        for (int r = 0; r != ROUNDS; ++r) {
            while (handed.load(std::memory_order_acquire) != r) {
            }
            slot = cot::event();
            dropped.store(r, std::memory_order_release);
        }
    });
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        round.store(r, std::memory_order_release);
        while (handed.load(std::memory_order_acquire) != r) {
        }
        m.unlock();
        unlocked.store(r, std::memory_order_release);
        while (finished.load(std::memory_order_acquire) != r) {
        }
    }
    waiter.join();
    dropper.join();
    assert(stuck == 0 && "await left waiting on a request the mutex discarded");
    std::cerr << "reawait_vs_drop_vs_unlock: ok\n";
}

// TEST: `cot::attempt` on a mutex gives up (its event triggers) while another
// thread unlocks the mutex. The attempt gets the mutex or not, but the mutex
// is never left held by nobody. Rounds alternate which thread moves first.
void test_attempt_vs_grant() {
    constexpr int ROUNDS = 100000;
    cot::mutex m;
    std::atomic<int> round{-1}, pending{-1}, go{-1}, gave_up{-1}, finished{-1};
    std::thread waiter([&] {
        auto attempter = [&](bool shared, cot::event ev) -> cot::task<> {
            if (shared) {
                cot::shared_lock g = co_await cot::attempt(m.lock_shared(), ev);
            } else {
                cot::unique_lock g = co_await cot::attempt(m, ev);
            }
        };
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            cot::event ev;
            auto t = attempter(r % 2, ev);  // waits: main holds the mutex
            pending.store(r, std::memory_order_release);
            if (r % 4 < 2) {
                while (go.load(std::memory_order_acquire) != r) {
                }
            }
            ev.trigger();                   // give up; races with the grant
            gave_up.store(r, std::memory_order_release);
            while (!t.done()) {
                cot::loop();
            }
            finished.store(r, std::memory_order_release);
        }
    });
    int leaked = 0;
    for (int r = 0; r != ROUNDS; ++r) {
        bool locked = m.try_lock();
        assert(locked);
        round.store(r, std::memory_order_release);
        while (pending.load(std::memory_order_acquire) != r) {
        }
        if (r % 4 >= 2) {
            while (gave_up.load(std::memory_order_acquire) != r) {
            }
        }
        go.store(r, std::memory_order_release);
        m.unlock();                     // races with the attempt giving up
        while (finished.load(std::memory_order_acquire) != r) {
        }
        if (m.try_lock()) {
            m.unlock();
        } else {
            ++leaked;                   // held by nobody
            r % 2 ? m.unlock_shared() : m.unlock();
        }
    }
    waiter.join();
    assert(leaked == 0 && "mutex left held after an attempt gave up");
    std::cerr << "attempt_vs_grant: ok\n";
}

// TEST: two threads dropping the last two references to an fd at the same
// time close it exactly once
void test_fd_deref_race() {
    constexpr int ROUNDS = 20000;
    std::optional<cot::fd> slots[2];
    std::atomic<int> round{-1};
    std::atomic<int> done{0};
    auto worker = [&](int i) {
        for (int r = 0; r != ROUNDS; ++r) {
            while (round.load(std::memory_order_acquire) != r) {
            }
            slots[i].reset();
            done.fetch_add(1, std::memory_order_acq_rel);
        }
    };
    std::thread t0(worker, 0), t1(worker, 1);
    int leaked = 0;
    for (int r = 0; r != ROUNDS; ++r) {
        int p[2];
        assert(pipe(p) == 0);
        ::close(p[1]);
        slots[0].emplace(p[0]);
        slots[1].emplace(*slots[0]);
        done.store(0, std::memory_order_relaxed);
        round.store(r, std::memory_order_release);
        while (done.load(std::memory_order_acquire) != 2) {
        }
        if (fcntl(p[0], F_GETFD) != -1) {
            ++leaked;
            ::close(p[0]);
        }
    }
    t0.join();
    t1.join();
    assert(leaked == 0 && "fd leaked by concurrent deref");
    std::cerr << "fd_deref_race: ok\n";
}

// TEST: event::set_user_flags isn't lost to a concurrent holder of the event's
// internal lock (whose unlock used to restore stale flags)
void test_user_flags_vs_lock() {
    cot::event ev;
    auto* eb = ev.handle().get();
    std::atomic<bool> stop{false};
    std::atomic<unsigned> cycles{0};
    std::thread locker([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            auto f = eb->lock();
            for (int i = 0; i != 50; ++i) {
                cot::detail::spinlock_hint();
            }
            eb->unlock(f);
            cycles.fetch_add(1, std::memory_order_release);
        }
    });
    int lost = 0;
    for (int k = 0; k != 20000; ++k) {
        int want = 1 + k % 15;
        ev.set_user_flags(want);
        // wait until any lock held during the set has been released
        unsigned c = cycles.load(std::memory_order_acquire);
        while (cycles.load(std::memory_order_acquire) < c + 2) {
        }
        if (ev.user_flags() != want) {
            ++lost;
        }
    }
    stop = true;
    locker.join();
    assert(lost == 0 && "set_user_flags lost to concurrent unlock");
    std::cerr << "user_flags_vs_lock: ok\n";
}

// TEST: an event with several waiters on each of two drivers, triggered by a
// third thread. Every waiter runs, on its own driver.
void test_event_waiters_two_drivers() {
    constexpr int ROUNDS = 300, NWAITERS = 3;
    for (int round = 0; round != ROUNDS; ++round) {
        cot::event ev;
        std::atomic<int> ready{0}, ran{0};
        std::atomic<bool> triggered{false};

        auto body = [&] {
            auto waiter = [&](cot::event e, std::thread::id home) -> cot::task<> {
                co_await e;
                assert(std::this_thread::get_id() == home);
                ran.fetch_add(1, std::memory_order_relaxed);
            };
            std::optional<cot::driver_guard> guard(std::in_place);
            std::vector<cot::task<>> waiters;
            for (int i = 0; i != NWAITERS; ++i) {
                waiters.push_back(waiter(ev, std::this_thread::get_id()));
            }
            auto finish = [&]() -> cot::task<> {
                for (auto& w : waiters) {
                    co_await w;
                }
                guard.reset();
            };
            auto ft = finish();
            ready.fetch_add(1, std::memory_order_release);
            cot::loop();
            assert(ft.done());

            // let the trigger finish with this driver before it goes away
            while (!triggered.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            cot::loop();
        };

        std::thread t1(body), t2(body);
        while (ready.load(std::memory_order_acquire) != 2) {
            std::this_thread::yield();
        }
        ev.trigger();
        triggered.store(true, std::memory_order_release);
        t1.join();
        t2.join();
        assert(ran.load() == 2 * NWAITERS);
    }
    std::cerr << "test_event_waiters_two_drivers: ok\n";
}


cot::task<> publish_reader(cot::event e, const int* value, int* result) {
    cot::driver_guard guard;
    co_await e;
    *result = *value;
}

// TEST: what a thread writes before it triggers an event is visible to
// whoever then finds the event triggered, with nothing else ordering the two
// threads. A coroutine finds out by awaiting the event, whether or not the
// event had already triggered, or by asking `triggered()`.
// (A failure shows up as a ThreadSanitizer report.)
void test_trigger_publishes() {
    for (int round = 0; round != 300; ++round) {
        int value = 0, result = 0;
        cot::event e;
        // relaxed, so that this flag does not itself order the threads
        std::atomic<bool> triggered{false};
        std::thread th([&, e, round]() mutable {
            value = round + 1;
            e.trigger();
            triggered.store(true, std::memory_order_relaxed);
        });
        if (round % 3 == 0) {
            // the coroutine awaits an event that has already triggered
            while (!triggered.load(std::memory_order_relaxed)) {
                std::this_thread::yield();
            }
        }
        if (round % 3 != 2) {
            auto t = publish_reader(e, &value, &result);
            cot::loop();
            assert(t.done());
        } else {
            while (!e.triggered()) {
                std::this_thread::yield();
            }
            result = value;
        }
        assert(result == round + 1);
        th.join();
    }
    std::cerr << "test_trigger_publishes: ok\n";
}


// TEST: an event constructed on one thread, awaited on a second, and
// triggered by a third. The awaiting driver cannot tell that the event will
// trigger, so its loop() returns at once unless something keeps it running:
// a driver_guard, until the guarded coroutine has run, or keepalive(), until
// the coroutines woken by the event's trigger have run.
void test_driver_guard_keepalive() {
    for (bool use_guard : {true, false}) {
        cot::event ev;
        std::atomic<int> phase{0};

        std::thread waiter([&] {
            auto unguarded = [](cot::event e) -> cot::task<> {
                co_await e;
            };
            auto guarded = [](cot::event e) -> cot::task<> {
                cot::driver_guard guard;
                co_await e;
            };

            cot::event never;
            auto t0 = unguarded(never);
            cot::loop();                // nothing to wait for
            assert(!t0.done());

            if (!use_guard) {
                cot::keepalive(ev);
            }
            auto t = use_guard ? guarded(ev) : unguarded(ev);
            assert(cot::poll());        // outstanding work
            phase.store(1, std::memory_order_release);
            cot::loop();
            assert(ev.triggered());
            assert(t.done());

            // let the trigger finish with this driver before it goes away
            while (phase.load(std::memory_order_acquire) < 2) {
                std::this_thread::yield();
            }
            cot::loop();
            assert(t.done());
        });

        std::thread trigger([&] {
            while (phase.load(std::memory_order_acquire) < 1) {
                std::this_thread::yield();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ev.trigger();
            phase.store(2, std::memory_order_release);
        });

        waiter.join();
        trigger.join();
    }
    std::cerr << "driver_guard_keepalive: ok\n";
}

// TEST: keepalive(e) keeps loop() running until the coroutines woken by e's
// trigger have run, whether they wait for e itself or through a combinator.
// Another thread triggers e, and the waiting thread runs its loop just once.
// (The loop must not stop as soon as e reads as triggered: the triggering
// thread makes that true before it posts the coroutines it woke.)
void test_keepalive_trigger_race() {
    for (bool combinator : {false, true}) {
        for (int round = 0; round != 500; ++round) {
            cot::event e;
            std::atomic<bool> started{false};

            std::thread waiter([&] {
                auto direct = [](cot::event e) -> cot::task<> {
                    co_await e;
                };
                auto combined = [](cot::event e) -> cot::task<> {
                    cot::event never;
                    co_await cot::any(e, never);
                };

                cot::keepalive(e);
                auto t = combinator ? combined(e) : direct(e);
                started.store(true, std::memory_order_release);
                cot::loop();
                assert(t.done());
            });

            while (!started.load(std::memory_order_acquire)) {
            }
            // vary when the trigger lands
            for (volatile int spin = (round % 64) * 8; spin != 0; spin = spin - 1) {
            }
            e.trigger();
            waiter.join();
        }
    }
    std::cerr << "keepalive_trigger_race: ok\n";
}

// TEST: a real-time loop kept alive only by keepalive(e) blocks, and wakes
// when another thread triggers e. (The driver must be listening for e:
// otherwise the trigger tells it nothing, and the loop sleeps on.)
void test_keepalive_wakes_loop() {
    cot::event e;
    std::atomic<bool> looping{false};
    std::chrono::steady_clock::duration waited{};

    std::thread waiter([&] {
        cot::driver::current->set_clock(cot::clock::real_time);
        cot::keepalive(e);
        looping.store(true, std::memory_order_release);
        auto start = std::chrono::steady_clock::now();
        cot::loop();
        waited = std::chrono::steady_clock::now() - start;
    });

    while (!looping.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // let it block
    e.trigger();
    waiter.join();
    assert(waited < std::chrono::seconds(30));
    std::cerr << "keepalive_wakes_loop: ok\n";
}

// TEST: a virtual-time loop with nothing to run and no timers blocks, rather
// than spinning, until another thread or a file descriptor gives it work
void test_virtual_idle_blocks() {
    // CPU seconds used by the whole process while `f` runs
    auto cpu_during = [](auto f) {
        std::clock_t start = std::clock();
        f();
        return double(std::clock() - start) / CLOCKS_PER_SEC;
    };

    // kept alive by a `driver_guard`; woken by another thread's trigger
    {
        cot::event e;
        bool woken = false;
        std::thread th([&] {
            auto fn = [&]() -> cot::task<> {
                cot::driver_guard guard;
                co_await e;
                woken = true;
            };
            auto t = fn();
            cot::loop();
            assert(t.done());
        });
        double cpu = cpu_during([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        });
        e.trigger();
        th.join();
        assert(woken);
        assert(cpu < 0.2);
    }

    // waiting on a file descriptor; woken when it becomes readable
    {
        int pfd[2];
        int r = pipe(pfd);
        assert(r == 0);
        cot::fd rf(pfd[0]);
        cot::set_nonblocking(rf);
        char ch = 0;
        auto fn = [&]() -> cot::task<> {
            auto n = co_await cot::read(rf, &ch, 1);
            assert(n && *n == 1);
        };
        auto t = fn();
        std::thread th([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            ssize_t n = write(pfd[1], "x", 1);
            assert(n == 1);
        });
        auto start = cot::steady_now();
        double cpu = cpu_during([] { cot::loop(); });
        th.join();
        close(pfd[1]);
        assert(t.done() && ch == 'x');
        assert(cpu < 0.2);
        // the virtual clock moved only by steps, not by the time we waited
        assert(cot::steady_now() - start < std::chrono::milliseconds(1));
    }
    std::cerr << "virtual_idle_blocks: ok\n";
}

// TEST: the manual's nonblocking_stat(): a coroutine waits, under a
// driver_guard, for a result that another thread computes
static cot::task<struct stat> nonblocking_stat(std::string path) {
    // receive return value from thread
    // (The shared_ptr avoids undefined behavior if the coroutine is cancelled
    // while the thread is still running.)
    struct result_struct { struct stat st; int status; int err; };
    auto result = std::make_shared<result_struct>();

    cot::event notifier;           // communicate from thread to coroutine
    std::thread([=] () mutable {
        result->status = stat(path.c_str(), &result->st);
        result->err = errno;
        notifier.trigger();
    }).detach();

    cot::driver_guard guard;       // prevent early exit from event loop
    co_await notifier;             // coroutine waits for thread

    if (result->status != 0) {
        throw std::system_error(result->err, std::generic_category());
    }
    co_return result->st;
}

void test_nonblocking_stat() {
    bool is_dir = false;
    std::error_code ec;
    auto fn = [&]() -> cot::task<> {
        struct stat st = co_await nonblocking_stat("/");
        is_dir = S_ISDIR(st.st_mode);
        try {
            (void) co_await nonblocking_stat("/nonexistent/cotamer-test");
        } catch (const std::system_error& e) {
            ec = e.code();
        }
    };
    auto t = fn();
    cot::loop();
    assert(t.done() && is_dir);
    assert(ec == std::errc::no_such_file_or_directory);
    std::cerr << "nonblocking_stat: ok\n";
}

// Coroutines for the thread-exit tests. They take their arguments by value:
// nothing on the exiting thread's stack may be referenced afterwards.
static cot::task<> exit_waiter(cot::event e, std::atomic<bool>* resumed) {
    co_await e;
    resumed->store(true);
}

static cot::task<> exit_sleeper(std::shared_ptr<int>) {
    co_await cot::after(std::chrono::hours(1));
}

// TEST: a coroutine whose thread has exited never runs again, whether its
// driver is still retired or a new thread has taken it over. Triggering the
// coroutine's event and destroying the coroutine are both safe.
void test_thread_exit_event_waiter() {
    for (int adopt = 0; adopt != 2; ++adopt) {
        cot::event e;
        std::atomic<bool> resumed{false};
        cot::task<> t;
        cot::driver* drv = nullptr;
        std::thread([&] {
            drv = cot::driver::current.get();
            t = exit_waiter(e, &resumed);
            cot::loop();
        }).join();
        assert(!t.done());

        if (!adopt) {
            e.trigger();
            cot::loop();
        } else {
            // a new thread takes over the driver, then runs its loop after
            // the event has triggered
            std::atomic<int> state{0};
            std::thread nt([&] {
                assert(cot::driver::current.get() == drv);
                state.store(1, std::memory_order_release);
                while (state.load(std::memory_order_acquire) != 2) {
                    std::this_thread::yield();
                }
                cot::loop();
                // an event this thread triggers doesn't run it either
                cot::event e2;
                std::atomic<bool> resumed2{false};
                auto t2 = exit_waiter(e2, &resumed2);
                e2.trigger();
                cot::loop();
                assert(resumed2.load());
            });
            while (state.load(std::memory_order_acquire) != 1) {
                std::this_thread::yield();
            }
            e.trigger();
            state.store(2, std::memory_order_release);
            nt.join();
        }
        assert(!resumed.load() && !t.done());
        t = cot::task<>();
    }
    std::cerr << "test_thread_exit_event_waiter: ok\n";
}

// TEST: a driver_guard left over from a thread that has exited does not
// count against, and cannot uncount, the thread that takes over its driver
void test_thread_exit_driver_guard() {
    std::optional<cot::driver_guard> g;
    cot::driver* drv = nullptr;
    std::thread([&] {
        drv = cot::driver::current.get();
        g.emplace();
        assert(!drv->empty());
    }).join();
    std::thread([&] {
        assert(cot::driver::current.get() == drv && drv->empty());
        cot::driver_guard mine;
        assert(!drv->empty());
        g.reset();
        assert(!drv->empty());
    }).join();
    std::cerr << "test_thread_exit_driver_guard: ok\n";
}

// TEST: an event triggered while its waiter's thread is exiting
void test_thread_exit_trigger_race() {
    constexpr int ROUNDS = 2000;
    for (int round = 0; round != ROUNDS; ++round) {
        cot::event e;
        std::atomic<bool> resumed{false}, started{false};
        std::optional<cot::task<>> t;
        std::thread th([&] {
            t.emplace(exit_waiter(e, &resumed));
            started.store(true, std::memory_order_release);
            if (round % 2) {
                cot::poll();
            }
        });
        while (!started.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        e.trigger();
        th.join();
        t.reset();
    }
    std::cerr << "test_thread_exit_trigger_race: ok\n";
}


// swallows the clearing exception, then waits on `e`
cot::task<> exit_stubborn_waiter(cot::event e, std::atomic<int>* stage) {
    try {
        co_await cot::after(std::chrono::hours(1));
    } catch (...) {
        stage->store(1);
    }
    co_await e;
    stage->store(2);
}

cot::task<> exit_late_waiter(cot::event e, std::atomic<int>* stage) {
    stage->store(1);
    co_await e;
    stage->store(2);
}

// starts `exit_late_waiter` when destroyed
struct exit_spawner {
    cot::event e;
    std::atomic<int>* stage;
    cot::task<>* task;
    cot::driver** drv;
    ~exit_spawner() {
        *drv = cot::driver::current.get();
        *task = exit_late_waiter(e, stage);
    }
};

cot::task<> exit_spawning_sleeper(cot::event e, std::atomic<int>* stage,
                                  cot::task<>* task, cot::driver** drv) {
    exit_spawner spawner{e, stage, task, drv};
    co_await cot::after(std::chrono::hours(1));
}

// TEST: coroutines unwound when their thread exits can still use the
// thread's driver. One catches the exception and waits again; another has a
// destructor that starts a new coroutine. None of them runs afterwards, even
// on a thread that takes the driver over.
void test_thread_exit_unwind() {
    cot::event e;
    std::atomic<int> stubborn{0}, late{0};
    cot::task<> stubborn_task, late_task;
    cot::driver* drv = nullptr;
    cot::driver* unwind_drv = nullptr;
    std::thread([&] {
        drv = cot::driver::current.get();
        stubborn_task = exit_stubborn_waiter(e, &stubborn);
        exit_spawning_sleeper(e, &late, &late_task, &unwind_drv).detach();
    }).join();
    assert(unwind_drv == drv);
    assert(stubborn.load() == 1 && late.load() == 1);

    std::atomic<int> state{0};
    std::thread nt([&] {
        assert(cot::driver::current.get() == drv);
        state.store(1, std::memory_order_release);
        while (state.load(std::memory_order_acquire) != 2) {
            std::this_thread::yield();
        }
        cot::loop();
    });
    while (state.load(std::memory_order_acquire) != 1) {
        std::this_thread::yield();
    }
    e.trigger();
    state.store(2, std::memory_order_release);
    nt.join();
    assert(stubborn.load() == 1 && late.load() == 1);
    assert(!stubborn_task.done() && !late_task.done());
    stubborn_task = cot::task<>();
    late_task = cot::task<>();
    std::cerr << "test_thread_exit_unwind: ok\n";
}

// records whether its thread still has a driver when it is destroyed
struct exit_driver_observer {
    std::atomic<int>* result = nullptr;
    ~exit_driver_observer() {
        result->store(cot::driver::current.get() ? 2 : 1);
    }
};

// TEST: a thread has no driver once its driver has retired. Thread-local
// objects destroyed after that see a null `driver::current`, not the
// retired driver.
void test_thread_exit_no_driver() {
    std::atomic<int> result{0};
    std::thread([&] {
        // constructed before the thread's driver, so destroyed after it
        thread_local exit_driver_observer observer;
        observer.result = &result;
        cot::driver* drv = cot::driver::current.get();
        assert(drv);
        (void) drv;
    }).join();
    assert(result.load() == 1);
    std::cerr << "test_thread_exit_no_driver: ok\n";
}

// TEST: a later thread reuses the driver of a thread that has exited, in
// its initial state; threads alive at the same time have different drivers
void test_driver_reuse() {
    cot::driver* first = nullptr;
    auto frame = std::make_shared<int>(0);
    std::vector<std::unique_ptr<cot::driver_guard>> guards;
    for (int i = 0; i != 100; ++i) {
        std::thread([&] {
            auto drv = cot::driver::current.get();
            if (!first) {
                first = drv;
            }
            assert(drv == first && drv->empty());
            assert(drv->clock() == cot::clock::virtual_time);
            assert(cot::steady_now().time_since_epoch() == cot::duration::zero());
            // advance the clock, and leave a coroutine and a guard behind
            auto t = exit_sleeper(nullptr);
            cot::loop();
            assert(t.done() && cot::steady_now().time_since_epoch() >= std::chrono::hours(1));
            exit_sleeper(frame).detach();
            guards.push_back(std::make_unique<cot::driver_guard>());
        }).join();
        assert(frame.use_count() == 1); // the thread's exit cleared the sleeper
    }

    std::atomic<cot::driver*> drvs[2] = {nullptr, nullptr};
    std::atomic<bool> go{false};
    auto body = [&](int i) {
        drvs[i].store(cot::driver::current.get(), std::memory_order_release);
        while (!go.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    };
    std::thread t0(body, 0), t1(body, 1);
    while (!drvs[0].load(std::memory_order_acquire)
           || !drvs[1].load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    assert(drvs[0].load() != drvs[1].load());
    assert(drvs[0].load() != cot::driver::current.get()
           && drvs[1].load() != cot::driver::current.get());
    go.store(true, std::memory_order_release);
    t0.join();
    t1.join();
    std::cerr << "test_driver_reuse: ok\n";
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
        fn();
    };

    run("cross_thread_trigger", test_cross_thread_trigger);
    run("trigger_publishes", test_trigger_publishes);
    run("event_waiters_two_drivers", test_event_waiters_two_drivers);
    run("thread_exit_event_waiter", test_thread_exit_event_waiter);
    run("thread_exit_driver_guard", test_thread_exit_driver_guard);
    run("thread_exit_trigger_race", test_thread_exit_trigger_race);
    run("thread_exit_unwind", test_thread_exit_unwind);
    run("thread_exit_no_driver", test_thread_exit_no_driver);
    run("driver_reuse", test_driver_reuse);
    run("user_flags_vs_lock", test_user_flags_vs_lock);
    run("fd_deref_race", test_fd_deref_race);
    run("lock_drop_vs_grant", test_lock_drop_vs_grant);
    run("waiter_destroy_vs_grant", test_waiter_destroy_vs_grant);
    run("guard_attempt_drop_vs_grant", test_guard_attempt_drop_vs_grant);
    run("attempt_vs_grant", test_attempt_vs_grant);
    run("lock_event_vs_unlock", test_lock_event_vs_unlock);
    run("hand_trigger_vs_grant", test_hand_trigger_vs_grant);
    run("reawait_vs_drop_vs_unlock", test_reawait_vs_drop_vs_unlock);
    run("cross_thread_any", test_cross_thread_any);
    run("cross_thread_multi", test_cross_thread_multi);
    run("independent_drivers", test_independent_drivers);
    run("cross_thread_already_triggered", test_cross_thread_already_triggered);
    run("torture_hammer", test_torture_hammer);
    run("torture_same_event", test_torture_same_event);
    run("torture_quorum_race", test_torture_quorum_race);
    run("torture_nested_quorum", test_torture_nested_quorum);
    run("torture_bidirectional", test_torture_bidirectional);
    run("torture_inject_during_loop", test_torture_inject_during_loop);
    run("torture_any_race", test_torture_any_race);
    run("leak_any", test_leak_any);
    run("leak_nested", test_leak_nested);
    run("leak_await", test_leak_await);
    run("torture_destroy_trigger_race", test_torture_destroy_trigger_race);
    run("torture_quorum_deref_race", test_torture_quorum_deref_race);
    run("torture_mutex", test_torture_mutex);
    run("torture_mutex_trylock", test_torture_mutex_trylock);
    run("thread_event_empty", test_thread_event_empty);
    run("driver_guard_keepalive", test_driver_guard_keepalive);
    run("keepalive_trigger_race", test_keepalive_trigger_race);
    run("keepalive_wakes_loop", test_keepalive_wakes_loop);
    run("virtual_idle_blocks", test_virtual_idle_blocks);
    run("nonblocking_stat", test_nonblocking_stat);

    if (ran == 0) {
        std::print(std::cerr, "No matching tests\n");
        exit(1);
    } else {
        std::print(std::cerr, "*** done ***\n");
        exit(0);
    }
}
