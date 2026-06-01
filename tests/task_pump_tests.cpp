#include <catch2/catch_test_macros.hpp>

#include "http_lifecycle.hpp"
#include "task_pump.hpp"

TEST_CASE("task can wait and be woken by matching event") {
    task_pump::reset();
    const task_pump::TaskId task = task_pump::create_task();

    REQUIRE(task != task_pump::INVALID_TASK_ID);
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::HttpRequest));
    CHECK(task_pump::state(task) == task_pump::TaskState::Waiting);

    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::HttpRequest, .arg0 = 7},
        task_pump::EventDelivery::Durable
    ));

    CHECK(task_pump::state(task) == task_pump::TaskState::Runnable);
    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    CHECK(event.kind == task_pump::EventKind::HttpRequest);
    CHECK(event.arg0 == 7);
}

TEST_CASE("unrelated event does not wake task") {
    task_pump::reset();
    const task_pump::TaskId task = task_pump::create_task();

    REQUIRE(task_pump::wait(task, task_pump::WaitReason::HttpRequest));
    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::VirtioRx},
        task_pump::EventDelivery::DropIfNoWaiter
    ));

    CHECK(task_pump::state(task) == task_pump::TaskState::Waiting);
    CHECK(task_pump::wait_reason(task) == task_pump::WaitReason::HttpRequest);
}

TEST_CASE("finished task is not resumed") {
    task_pump::reset();
    const task_pump::TaskId task = task_pump::create_task();

    REQUIRE(task_pump::finish(task));
    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::HttpRequest},
        task_pump::EventDelivery::Durable
    ));

    CHECK(task_pump::state(task) == task_pump::TaskState::Finished);
    CHECK_FALSE(task_pump::take_event(task, nullptr));
}

TEST_CASE("queued event wakes later matching wait") {
    task_pump::reset();
    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::HttpRequest, .arg0 = 11},
        task_pump::EventDelivery::Durable
    ));

    const task_pump::TaskId task = task_pump::create_task();
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::HttpRequest));

    CHECK(task_pump::state(task) == task_pump::TaskState::Runnable);
    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    CHECK(event.arg0 == 11);
}

TEST_CASE("durable queue high-water tracks retained semantic events") {
    task_pump::reset();

    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::HttpRequest, .arg0 = 1},
        task_pump::EventDelivery::Durable
    ));
    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::EventPortFinish, .arg0 = 2},
        task_pump::EventDelivery::Durable
    ));

    task_pump::StatsSnapshot snapshot = task_pump::stats();
    CHECK(snapshot.durable_queue_depth == 2);
    CHECK(snapshot.durable_queue_high_water == 2);

    const task_pump::TaskId task = task_pump::create_task();
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::HttpRequest));

    snapshot = task_pump::stats();
    CHECK(snapshot.durable_queue_depth == 1);
    CHECK(snapshot.durable_queue_high_water == 2);
}

TEST_CASE("no-waiter VirtioRx spam does not fill durable event queue") {
    task_pump::reset();

    for (size_t i = 0; i < task_pump::MAX_EVENTS * 4; ++i) {
        REQUIRE(task_pump::publish(
            task_pump::Event{.kind = task_pump::EventKind::VirtioRx, .arg0 = i},
            task_pump::EventDelivery::DropIfNoWaiter
        ));
    }

    task_pump::StatsSnapshot snapshot = task_pump::stats();
    CHECK(snapshot.durable_queue_depth == 0);
    CHECK(snapshot.durable_queue_high_water == 0);
    CHECK(snapshot.kinds[static_cast<size_t>(task_pump::EventKind::VirtioRx)].published_total == task_pump::MAX_EVENTS * 4);
    CHECK(snapshot.kinds[static_cast<size_t>(task_pump::EventKind::VirtioRx)].dropped_no_waiter_total == task_pump::MAX_EVENTS * 4);

    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::HttpRequest, .arg0 = 99},
        task_pump::EventDelivery::Durable
    ));

    const task_pump::TaskId task = task_pump::create_task();
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::HttpRequest));
    CHECK(task_pump::state(task) == task_pump::TaskState::Runnable);

    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    CHECK(event.kind == task_pump::EventKind::HttpRequest);
    CHECK(event.arg0 == 99);

    snapshot = task_pump::stats();
    CHECK(snapshot.durable_queue_depth == 0);
    CHECK(snapshot.durable_queue_high_water == 1);
    CHECK(snapshot.kinds[static_cast<size_t>(task_pump::EventKind::HttpRequest)].delivered_total == 1);
}

TEST_CASE("durable EventPortFinish survives before waiter") {
    task_pump::reset();

    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::EventPortFinish, .arg0 = 123},
        task_pump::EventDelivery::Durable
    ));

    const task_pump::TaskId task = task_pump::create_task();
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::EventPortFinish));

    CHECK(task_pump::state(task) == task_pump::TaskState::Runnable);
    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    CHECK(event.kind == task_pump::EventKind::EventPortFinish);
    CHECK(event.arg0 == 123);

    const task_pump::StatsSnapshot snapshot = task_pump::stats();
    CHECK(snapshot.durable_queue_depth == 0);
    CHECK(snapshot.durable_queue_high_water == 1);
    CHECK(snapshot.kinds[static_cast<size_t>(task_pump::EventKind::EventPortFinish)].delivered_total == 1);
}

TEST_CASE("completed HTTP request leaves no pending durable event") {
    task_pump::reset();
    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::HttpRequest, .arg0 = 77},
        task_pump::EventDelivery::Durable
    ));

    const task_pump::TaskId task = task_pump::create_task();
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::HttpRequest));
    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    REQUIRE(task_pump::finish(task));

    const task_pump::StatsSnapshot snapshot = task_pump::stats();
    CHECK(snapshot.durable_queue_depth == 0);
    CHECK(task_pump::durable_queue_empty());
    CHECK(snapshot.durable_queue_high_water == 1);
}

TEST_CASE("drop-if-no-waiter event still wakes matching waiter") {
    task_pump::reset();
    const task_pump::TaskId task = task_pump::create_task();

    REQUIRE(task_pump::wait(task, task_pump::WaitReason::VirtioRx));
    REQUIRE(task_pump::publish(
        task_pump::Event{.kind = task_pump::EventKind::VirtioRx, .arg0 = 5},
        task_pump::EventDelivery::DropIfNoWaiter
    ));

    CHECK(task_pump::state(task) == task_pump::TaskState::Runnable);
    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    CHECK(event.kind == task_pump::EventKind::VirtioRx);
    CHECK(event.arg0 == 5);
}

TEST_CASE("HTTP final TX deferred completion wakes event finish waiter") {
    task_pump::reset();
    http_lifecycle::DeferredResponseCompletion completion{};
    constexpr uint64_t event_id = 42;
    constexpr size_t connection_index = 3;

    http_lifecycle::begin_deferred_response_completion(completion, event_id, connection_index);
    CHECK(
        http_lifecycle::request_event_finish(completion, event_id) ==
        http_lifecycle::EventFinishResult::DeferredUntilTxComplete
    );

    const task_pump::TaskId task = task_pump::create_task();
    REQUIRE(task_pump::wait(task, task_pump::WaitReason::EventPortFinish));

    CHECK(
        http_lifecycle::complete_deferred_response_tx(completion, connection_index) ==
        http_lifecycle::DeferredTxCompleteResult::FinishedEvent
    );
    REQUIRE(task_pump::publish(task_pump::Event{
        .kind = task_pump::EventKind::EventPortFinish,
        .arg0 = event_id,
        .arg1 = connection_index,
    }, task_pump::EventDelivery::Durable));

    CHECK(task_pump::state(task) == task_pump::TaskState::Runnable);
    task_pump::Event event{};
    REQUIRE(task_pump::take_event(task, &event));
    CHECK(event.kind == task_pump::EventKind::EventPortFinish);
    CHECK(event.arg0 == event_id);
    CHECK(event.arg1 == connection_index);
}
