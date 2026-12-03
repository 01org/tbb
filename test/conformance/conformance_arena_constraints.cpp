/*
    Copyright (c) 2019-2025 Intel Corporation
    Copyright (c) 2025 UXL Foundation Contributors

    Licensed under the Apache License, Version 2.0 (the "License");
    you may not use this file except in compliance with the License.
    You may obtain a copy of the License at

        http://www.apache.org/licenses/LICENSE-2.0

    Unless required by applicable law or agreed to in writing, software
    distributed under the License is distributed on an "AS IS" BASIS,
    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    See the License for the specific language governing permissions and
    limitations under the License.
*/

//! \file conformance_arena_constraints.cpp
//! \brief Test for [info_namespace scheduler.task_arena] specifications

#include "common/common_arena_constraints.h"

#if __TBB_HWLOC_VALID_ENVIRONMENT

//! Testing all NUMA aware arenas can successfully execute tasks
//! \brief \ref interface \ref requirement
TEST_CASE("NUMA aware arenas task execution test") {
    system_info::initialize();
    for(auto& numa_index: oneapi::tbb::info::numa_nodes()) {
        oneapi::tbb::task_arena arena(oneapi::tbb::task_arena::constraints{numa_index});

        std::atomic<bool> task_done{false};
        arena.execute([&]{ task_done = true; });
        REQUIRE_MESSAGE(task_done, "Execute was performed but task was not executed.");

        task_done = false;
        arena.enqueue([&]{ task_done = true; });
        while(!task_done) { utils::yield(); }
    }
}

//! Testing NUMA topology traversal correctness
//! \brief \ref interface \ref requirement
TEST_CASE("Test NUMA topology traversal correctness") {
    system_info::initialize();
    std::vector<index_info> numa_nodes_info = system_info::get_numa_nodes_info();

    std::vector<oneapi::tbb::numa_node_id> numa_indexes = oneapi::tbb::info::numa_nodes();
    for (const auto& numa_id: numa_indexes) {
        // numa_info.index is set to 0 in numa_topology_parsing() if
        // no NUMA support is present.  No use comparing it with the
        // numa_id which is -1 when no NUMA support is present, so
        // handle -1 specially.
        auto pos = std::find_if(numa_nodes_info.begin(), numa_nodes_info.end(),
            [&](const index_info& numa_info){
             printf("numa_info.index %d == numa_id %d\n", numa_info.index, numa_id);
             return -1 == numa_id || numa_info.index == numa_id;
           }
        );

        REQUIRE_MESSAGE(pos != numa_nodes_info.end(), "Wrong, extra or repeated NUMA node index detected.");
        numa_nodes_info.erase(pos);
    }

    REQUIRE_MESSAGE(numa_nodes_info.empty(), "Some available NUMA nodes indexes were not detected.");
}

#if __HYBRID_CPUS_TESTING
//! Testing NUMA topology traversal correctness
//! \brief \ref interface \ref requirement
TEST_CASE("Test core types topology traversal correctness") {
    system_info::initialize();
    std::vector<index_info> core_types_info = system_info::get_cpu_kinds_info();
    std::vector<tbb::core_type_id> core_types = tbb::info::core_types();

    REQUIRE_MESSAGE(core_types_info.size() == core_types.size(), "Wrong core types number detected.");
    for (unsigned i = 0; i < core_types.size(); ++i) {
        REQUIRE_MESSAGE(core_types[i] == core_types_info[i].index, "Wrong core type index detected.");
    }
}
#endif /*__HYBRID_CPUS_TESTING*/

//! Testing create_numa_task_arenas helper function correctness
//! \brief \ref interface \ref requirement
TEST_CASE("Test create_numa_task_arenas conformance correctness") {
    system_info::initialize();
    auto numa_indices = oneapi::tbb::info::numa_nodes();
    using return_type = decltype(oneapi::tbb::create_numa_task_arenas());
    static_assert(
        std::is_same<std::vector<oneapi::tbb::task_arena>, return_type>::value,
        "Return type of oneapi::tbb::create_numa_task_arenas() does not match the expected type"
    );
    return_type numa_task_arenas = oneapi::tbb::create_numa_task_arenas();

    REQUIRE_MESSAGE(numa_task_arenas.size() == numa_indices.size(),
        "create_numa_task_arenas returns the same number of NUMA nodes as tbb::info::numa_nodes()");
    // Test that arenas are not initialized
    for (auto& ta : numa_task_arenas) {
        REQUIRE_MESSAGE(!ta.is_active(),
            "create_numa_task_arenas must return a vector of non-initialized arenas");
    }

    for (std::size_t numa_i = 0; numa_i < numa_indices.size(); ++numa_i) {
        oneapi::tbb::task_arena::constraints c{numa_indices[numa_i]};
        auto constraint_concurrency = oneapi::tbb::info::default_concurrency(c);
        REQUIRE_MESSAGE(constraint_concurrency == numa_task_arenas[numa_i].max_concurrency(),
            "Maximum concurrency level of task_arena should be the same as for constraints");
    }
}

//! Test that reserved slots parameter makes expected effect on task_arena objects
//! \brief \ref interface \ref error_guessing
TEST_CASE("Test reserved slots argument in create_numa_task_arenas") {
    // The testing approach can be described as:
    // - For every created NUMA-bound arena there are tasks enqueued into it, which wait on the
    //   barrier.
    // - The barrier waits for a number of comers equal to arena concurrency + 1.
    // - Among the comers there are worker and external threads whose numbers are adjusted in
    //   accordance to the test setup, which includes process affinity mask, NUMA node concurrency,
    //   cgroup's CPU limits set, number of reserved slots.
    // - Test waits for worker threads to join first. Giving them an opportunity to take even the
    //   reserved slots.
    // - Remaining slots are taken by external threads started in a separate thread, which is joined
    //   once the main external thread checks itself on the barrier without joining the arena.
    // - After execution, the expected number of participated worker and external threads is checked.

    struct join_arena_observer : tbb::task_scheduler_observer {
        join_arena_observer(tbb::task_arena &ta, int max_workers, int max_external_threads)
            : tbb::task_scheduler_observer(ta)
              , max_num_workers(max_workers), max_num_external_threads(max_external_threads)
        {
            observe(true);
        }

        void on_scheduler_entry(bool is_worker) override {
            int current;
            int expected_peak;
            if (is_worker) {
                // TODO: Adapt utils::ConcurrencyTracker for its reuse here and in the else branch below
                current = num_workers.fetch_add(1, std::memory_order_relaxed) + 1;
                expected_peak = current - 1;
                while (current > expected_peak &&
                       !peak_workers.compare_exchange_strong(
                           expected_peak, current, std::memory_order_relaxed)) {}

                REQUIRE_MESSAGE(current <= max_num_workers,
                                "More than expected worker threads has joined arena");
            } else {
                current = num_external_threads.fetch_add(1, std::memory_order_relaxed) + 1;
                expected_peak = current - 1;
                while (current > expected_peak &&
                       !peak_external_threads.compare_exchange_strong(
                           expected_peak, current, std::memory_order_relaxed)) {}
                REQUIRE_MESSAGE(current <= max_num_external_threads,
                                "More than expected external threads has joined arena");
            }
        }

        void on_scheduler_exit(bool is_worker) override {
            if (is_worker) {
                num_workers.fetch_sub(1, std::memory_order_relaxed);
            } else {
                num_external_threads.fetch_sub(1, std::memory_order_relaxed);
            }
        }

        const int max_num_workers;
        const int max_num_external_threads;
        std::atomic_int num_workers{};
        std::atomic_int num_external_threads{};
        std::atomic_int peak_workers{};
        std::atomic_int peak_external_threads{};
    };

    system_info::initialize();
    std::vector<index_info> numa_nodes_info = system_info::get_numa_nodes_info();
    int expected_numa_concurrency =
        std::max_element(numa_nodes_info.begin(), numa_nodes_info.end(),
            [](const index_info &lhs, const index_info &rhs) {
                return lhs.concurrency < rhs.concurrency;
            })->concurrency;

    // Having the only NUMA node means that the default number of workers is equal to concurrency of
    // that single NUMA node - 1. Thus, for zero reserved slots in an arena bound to that NUMA node,
    // workers won't be able to fully saturate it. Likewise, there can be other constraints imposed
    // on the library (e.g., Linux cgroups) that impact the default number of workers instantiated.
    // So, the test infers the maximum possible number of workers and adjust the test expectations
    // accordingly. Enqueued tasks are guaranteed a worker ("mandatory concurrency"), so the maximum
    // possible number of workers has to be at least 1.
    const int max_workers = std::max(1, int(utils::get_platform_max_threads()) - 1);

    for (int reserved_slots = 0; reserved_slots <= expected_numa_concurrency; ++reserved_slots) {
        auto numa_task_arenas = tbb::create_numa_task_arenas({}, reserved_slots);
        tbb::task_group tg{};
        for (auto& ta : numa_task_arenas) {
            // For the case when task_arena is created with both max_concurrency and reserved_slots
            // equal to 1 oneTBB creates a special additional worker to execute an "enqueue" task.
            // That may temporarily increase max_concurrency of task_arena to 2 instead of 1, hence
            // we read max_concurrency during that enqueued task execution.
            int ta_concurrency;
            ta.enqueue(
                [&ta_concurrency] { ta_concurrency = tbb::this_task_arena::max_concurrency(); }, tg
            );
            ta.wait_for(tg);

            const int num_workers = std::min(std::max(0, ta_concurrency - reserved_slots),
                                             max_workers);
            const int num_external_threads = ta_concurrency - num_workers;

            join_arena_observer observer{ta, num_workers, num_external_threads};

            utils::SpinBarrier barrier{(std::size_t)ta_concurrency + /*for main thread*/1};
            for (int w = 0; w < ta_concurrency; ++w) { // Enqueue a task for each arena slot
                ta.enqueue([&barrier] { barrier.wait(); }, tg);
            }

            // Waiting a bit to give workers an opportunity to occupy more arena slots than are
            // dedicated to workers. Thus, stressing the expectation that workers cannot occupy
            // reserved slots.
            std::this_thread::sleep_for(std::chrono::milliseconds{1});

            std::thread t([num_external_threads, &ta, &tg] {
                utils::NativeParallelFor(num_external_threads, [&ta, &tg](int) { ta.wait_for(tg); });
            });
            barrier.wait();
            t.join();

            observer.observe(false);
            ta.wait_for(tg);

            REQUIRE(observer.peak_workers == num_workers);
            REQUIRE(observer.peak_external_threads == num_external_threads);
        }
    }
}

#else /*!__TBB_HWLOC_VALID_ENVIRONMENT*/

//! Testing NUMA support interfaces validity when HWLOC is not present on system
//! \brief \ref interface \ref requirement
TEST_CASE("Test validity of NUMA interfaces when HWLOC is not present on the system") {
    std::vector<oneapi::tbb::numa_node_id> numa_indexes = oneapi::tbb::info::numa_nodes();
    std::vector<oneapi::tbb::task_arena> numa_arenas = oneapi::tbb::create_numa_task_arenas();
#if __TBB_SELF_CONTAINED_TBBBIND
    // Do lvalue-to-rvalue conversion to not odr-use tbb::task_arena::automatic
    REQUIRE_MESSAGE(numa_indexes[0] != static_cast<tbb::numa_node_id>(tbb::task_arena::automatic),
        "Index of NUMA node must NOT be pinned to tbb::task_arena::automatic, since self-contained TBBBind is loaded.");
#else
    REQUIRE_MESSAGE(numa_indexes.size() == 1,
        "Number of NUMA nodes must be pinned to 1, if we have no HWLOC on the system.");
    REQUIRE_MESSAGE(numa_indexes[0] == static_cast<tbb::numa_node_id>(tbb::task_arena::automatic),
        "Index of NUMA node must be pinned to tbb::task_arena::automatic, if we have no HWLOC on the system.");
    REQUIRE_MESSAGE(oneapi::tbb::info::default_concurrency(numa_indexes[0]) == utils::get_platform_max_threads(),
        "Concurrency for NUMA node must be equal to default_num_threads(), if we have no HWLOC on the system.");
    REQUIRE_MESSAGE(numa_arenas.size() == 1,
        "Number of NUMA-bound task_arena objects must be one if we have no HWLOC on the system");
#endif
}

#endif /*__TBB_HWLOC_VALID_ENVIRONMENT*/
