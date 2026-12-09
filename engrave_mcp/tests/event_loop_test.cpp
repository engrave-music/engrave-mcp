#include "event_loop.h"

#include <loia/arc.h>
#include <loia/atomic.h>
#include <loia/limits.h>
#include <loia/string.h>
#include <loia/test.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/vec.h>

namespace music { namespace {

TEST("EventLoopTest/SerialQueueDrainsFifoAcrossThreadsAndAfterClose") {
    SerialQueue queue;
    loia::Vec<int> seen;
    seen.reserve(201);

    loia::Thread worker([&] { queue.run(); });
    for (int i = 0; i < 200; ++i) {
        queue.post([&, i] {
            seen.push_back(i);
            if (i == 199) {
                // Tasks posted while draining after close() must still run before run() exits.
                queue.post([&] { seen.push_back(200); });
            }
        });
    }
    queue.close();
    worker.join();

    REQUIRE(seen.size() == 201u);
    for (int i = 0; i <= 200; ++i) {
        CHECK(seen[static_cast<usize>(i)] == i);
    }
}

TEST("EventLoopTest/TimerOrderAndCancelReleasesCaptureImmediately") {
    EventLoop loop;
    loia::Vec<int> order;
    auto sentinel = loia::make_arc<int>(7);
    const loia::Weak<int> weak_sentinel = sentinel;
    bool cancelled_long = false;

    const auto long_id = loop.schedule_after(loia::Duration::s(30), [sentinel = loia::move(sentinel), &order] { order.push_back(99); });
    REQUIRE(!weak_sentinel.expired());

    loia::ignore = loop.schedule_after(loia::Duration::ms(25), [&order] { order.push_back(2); });
    loia::ignore = loop.schedule_after(loia::Duration::ms(5), [&] {
        order.push_back(1);
        cancelled_long = loop.cancel_timer(long_id);
        // Cancelled timer's closure must have been destroyed before cancel_timer returned.
        CHECK(weak_sentinel.expired());
        CHECK(!loop.cancel_timer(long_id));
    });

    const auto start = loia::SteadyClock::now();
    loop.run();
    const auto elapsed = loia::SteadyClock::now() - start;

    CHECK(cancelled_long);
    CHECK(elapsed.as_ms() < 5000);
    REQUIRE(order.size() == 2u);
    CHECK(order[0] == 1);
    CHECK(order[1] == 2);
}

TEST("EventLoopTest/WorkGuardAndBatchDraining") {
    EventLoop loop;
    auto guard = loia::make_arc<EventLoop::WorkGuard>(loop.make_work_guard());
    loia::Vec<int> order;

    loia::Thread producer([&] {
        loia::this_thread::sleep_for(loia::Duration::ms(5));
        loop.post([&order] { order.push_back(1); });
        loop.post([&order, guard] {
            order.push_back(2);
            guard->reset();
        });
    });

    loop.run();
    producer.join();

    REQUIRE(order.size() == 2u);
    CHECK(order[0] == 1);
    CHECK(order[1] == 2);
}

TEST("EventLoopTest/CancelSignalEmitAndLateAssign") {
    auto sig = loia::make_arc<CancelSignal>();
    int calls = 0;
    sig->assign([sig, &calls] {
        ++calls;
        sig->clear();
    });
    sig->emit();
    sig->emit();
    CHECK(calls == 1);

    // Assigning after emit fires immediately once.
    sig->assign([&calls] { ++calls; });
    CHECK(calls == 2);
}

TEST("EventLoopTest/SerialQueueCancelEvictsPendingTaskAndReleasesCapture") {
    SerialQueue queue;
    loia::Vec<int> seen;
    auto sentinel = loia::make_arc<int>(42);
    const loia::Weak<int> weak_sentinel = sentinel;

    const auto id1 = queue.post([&] { seen.push_back(1); });
    const auto id2 = queue.post([sentinel = loia::move(sentinel), &seen] { seen.push_back(2); });
    const auto id3 = queue.post([&] { seen.push_back(3); });
    REQUIRE(static_cast<bool>(id1));
    REQUIRE(!weak_sentinel.expired());

    CHECK(queue.cancel(id2));
    CHECK(weak_sentinel.expired());
    CHECK(!queue.cancel(id2));

    queue.close();
    queue.run();

    REQUIRE(seen.size() == 2u);
    CHECK(seen[0] == 1);
    CHECK(seen[1] == 3);
    CHECK(!queue.cancel(id3));
}

TEST("EventLoopTest/TimerMaxDurationSaturatesWithoutOverflow") {
    EventLoop loop;
    bool short_fired = false;
    bool long_fired = false;

    const auto far_id = loop.schedule_after(loia::Duration::ns(loia::max_value<i64>()), [&] { long_fired = true; });
    loia::ignore = loop.schedule_after(loia::Duration::ms(2), [&] {
        short_fired = true;
        CHECK(loop.cancel_timer(far_id));
    });

    loop.run();
    CHECK(short_fired);
    CHECK(!long_fired);
}

TEST("EventLoopTest/WorkGuardReleaseFromWorkerDoesNotRaceLoopDestruction") {
    for (int i = 0; i < 64; ++i) {
        loia::Thread releaser;
        {
            EventLoop loop;
            auto guard = loia::make_arc<EventLoop::WorkGuard>(loop.make_work_guard());
            releaser = loia::Thread([guard = loia::move(guard)]() mutable { guard->reset(); });
            loop.run();
        }
        releaser.join();
    }
}

}} // namespace music
