#include "event_loop.h"

#include <stdexcept>

#include <gtest/gtest.h>
#include <loia/arc.h>
#include <loia/atomic.h>
#include <loia/string.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/vec.h>

namespace music { namespace {

TEST(EventLoopTest, SerialQueueDrainsFifoAcrossThreadsAndAfterClose) {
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

    ASSERT_EQ(seen.size(), 201u);
    for (int i = 0; i <= 200; ++i) {
        EXPECT_EQ(seen[static_cast<usize>(i)], i);
    }
}

TEST(EventLoopTest, TimerOrderAndCancelReleasesCaptureImmediately) {
    EventLoop loop;
    loia::Vec<int> order;
    auto sentinel = loia::make_arc<int>(7);
    const loia::Weak<int> weak_sentinel = sentinel;
    bool cancelled_long = false;

    const auto long_id = loop.schedule_after(loia::Duration::s(30), [sentinel = loia::move(sentinel), &order] { order.push_back(99); });
    ASSERT_FALSE(weak_sentinel.expired());

    loia::ignore = loop.schedule_after(loia::Duration::ms(25), [&order] { order.push_back(2); });
    loia::ignore = loop.schedule_after(loia::Duration::ms(5), [&] {
        order.push_back(1);
        cancelled_long = loop.cancel_timer(long_id);
        // Cancelled timer's closure must have been destroyed before cancel_timer returned.
        EXPECT_TRUE(weak_sentinel.expired());
        EXPECT_FALSE(loop.cancel_timer(long_id));
    });

    const auto start = loia::SteadyClock::now();
    loop.run([](const char *) { FAIL() << "Unexpected handler exception"; });
    const auto elapsed = loia::SteadyClock::now() - start;

    EXPECT_TRUE(cancelled_long);
    EXPECT_LT(elapsed.as_ms(), 5000);
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
}

TEST(EventLoopTest, WorkGuardAndHandlerExceptionDoNotDropBatch) {
    EventLoop loop;
    auto guard = loia::make_arc<EventLoop::WorkGuard>(loop.make_work_guard());
    loia::Vec<loia::String> errors;
    bool second_ran = false;

    loia::Thread producer([&] {
        loia::this_thread::sleep_for(loia::Duration::ms(5));
        loop.post([] { throw std::runtime_error("boom"); });
        loop.post([&second_ran, guard] {
            second_ran = true;
            guard->reset();
        });
    });

    loop.run([&errors](const char *msg) { errors.push_back(msg ? loia::String(msg) : loia::String("unknown")); });
    producer.join();

    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0], "boom");
    EXPECT_TRUE(second_ran);
}

TEST(EventLoopTest, CancelSignalEmitAndLateAssign) {
    auto sig = loia::make_arc<CancelSignal>();
    int calls = 0;
    sig->assign([sig, &calls] {
        ++calls;
        sig->clear();
    });
    sig->emit();
    sig->emit();
    EXPECT_EQ(calls, 1);

    // Assigning after emit fires immediately once.
    sig->assign([&calls] { ++calls; });
    EXPECT_EQ(calls, 2);
}

}} // namespace music
