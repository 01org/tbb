/*
    Copyright (c) 2005-2025 Intel Corporation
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

#include "arena_slot.h"
#include "arena.h"
#include "thread_data.h"

namespace tbb {
namespace detail {
namespace r1 {

//------------------------------------------------------------------------
// Arena Slot
//------------------------------------------------------------------------

d1::task* arena_slot::get_task(execution_data_ext& ed, isolation_type isolation) {
    detach_aggregation_buffer();

    bool all_tasks_checked = false;
    bool tasks_skipped = false;

    // A helper function to check the task isolation constraint. If not met, sets flags that indicate
    // skipped tasks. Returns the pointer to the task, or nullptr if the task cannot be executed.
    auto check_task_isolation = [&](d1::task* task_candidate) -> d1::task* {
        __TBB_ASSERT(task_candidate, nullptr);
        __TBB_ASSERT(!is_poisoned( task_candidate ), "A poisoned task cannot be processed");
        if (isolation == no_isolation || isolation == task_accessor::isolation(*task_candidate)) {
            return task_candidate;
        }
        // The task must be skipped due to isolation mismatch
        tasks_skipped = true;
        return nullptr;
    };
    // A helper function to detect and handle proxy tasks.
    // Returns the pointer to the real task, or nullptr if there is no task to execute.
    auto check_task_proxy = [&](d1::task* task_candidate) -> d1::task* {
        __TBB_ASSERT(task_candidate, nullptr);
        __TBB_ASSERT(!is_poisoned( task_candidate ), "A poisoned task cannot be processed");
        if (!task_accessor::is_proxy_task(*task_candidate)){
            return task_candidate;
        }
        task_proxy& tp = static_cast<task_proxy&>(*task_candidate);
        if ( d1::task *t = tp.extract_task<task_proxy::pool_bit>() ) {
            ed.affinity_slot = tp.slot;
            return t;
        }
        // Proxy was empty, so it's our responsibility to free it
        tp.allocator.delete_object(&tp, ed);
        return nullptr;
    };

    __TBB_ASSERT(is_task_pool_published(), nullptr);
    accessed_by_owner.store(true, std::memory_order_relaxed);
    // The current task position in the task pool.
    std::size_t T0 = tail.load(std::memory_order_relaxed);
    // The bounds of available tasks in the task pool. H0 is only used when the head bound is reached.
    std::size_t H0 = (std::size_t)-1, T = T0;
    d1::task* result = nullptr;
    do {
        // The full fence is required to sync the store of `tail` with the load of `head` (write-read barrier)
        T = --tail;
        // The acquire load of head is required to guarantee consistency of our task pool
        // when a thief rolls back the head.
        if ( (std::intptr_t)( head.load(std::memory_order_acquire) ) > (std::intptr_t)T ) {
            acquire_task_pool();
            H0 = head.load(std::memory_order_relaxed);
            if ( (std::intptr_t)H0 > (std::intptr_t)T ) {
                // The thief has not backed off - nothing to grab.
                __TBB_ASSERT( H0 == head.load(std::memory_order_relaxed)
                    && T == tail.load(std::memory_order_relaxed)
                    && H0 == T + 1, "victim/thief arbitration algorithm failure" );
                (tasks_skipped) ? release_task_pool() : reset_task_pool_and_leave();
                all_tasks_checked = true;
                break /*do-while*/;
            } else if ( H0 == T ) {
                // There is only one task in the task pool. If it can be taken, we want to reset the pool
                if ( task_pool_ptr[T] ) {
                    result = check_task_isolation( task_pool_ptr[T] ); // may update tasks_skipped
                }
                (tasks_skipped) ? release_task_pool() : reset_task_pool_and_leave();
                all_tasks_checked = true;
            } else {
                // Release task pool if there are still some tasks.
                // After the release, the tail will be less than T, thus a thief
                // will not attempt to get a task at the position T.
                release_task_pool();
            }
        }
        // Get a task from the pool at the position T.
        __TBB_ASSERT(tail.load(std::memory_order_relaxed) <= T || is_local_task_pool_quiescent(),
                "Is it safe to get a task at position T?");
        __TBB_ASSERT( !all_tasks_checked || H0 == T, nullptr );
        if ( task_pool_ptr[T] ) {
            if (!all_tasks_checked) {
                result = check_task_isolation( task_pool_ptr[T] ); // may update tasks_skipped
            }
            if ( result ) {
                // Isolation matches; check if there is a real task
                result = check_task_proxy( result );
                // If some tasks were skipped, mark the position as a hole, otherwise poison it.
                if ( tasks_skipped ) {
                    task_pool_ptr[T] = nullptr;
                } else {
                    poison_pointer( task_pool_ptr[T] );
                }

                if ( result ) break /*do-while*/;
            }
        }
        __TBB_ASSERT( !result, nullptr );
        if ( !tasks_skipped ) {
            poison_pointer( task_pool_ptr[T] );
            __TBB_ASSERT( T0 == T+1, nullptr );
            T0 = T;
        }
    } while ( /*!result &&*/ !all_tasks_checked );

    if ( tasks_skipped ) {
        __TBB_ASSERT( is_task_pool_published(), nullptr ); // the pool was not reset
        tail.store(T0, std::memory_order_release);
    }
    // At this point, skipped tasks - if any - are back in the pool bounds
    accessed_by_owner.store(false, std::memory_order_release);

    __TBB_ASSERT( (std::intptr_t)tail.load(std::memory_order_relaxed) >= 0, nullptr );
    __TBB_ASSERT( result || tasks_skipped || is_quiescent_local_task_pool_reset(), nullptr );

    if (result && task_accessor::is_aggregation_buffer(*result)) {
        result = distribute_aggregation_task(*ed.task_disp->get_thread_data().my_arena, *static_cast<aggregation_task*>(result));
    }

    return result;
}

d1::task* arena_slot::steal_task(arena& a, isolation_type isolation, std::size_t slot_index, arena_slot& stealer_slot) {
    d1::task** victim_pool = lock_task_pool<pool_bounded_wait>();

    if (victim_pool == LockedTaskPool || victim_pool == EmptyTaskPool) {
        return nullptr;
    }
    d1::task* result = nullptr;
    std::size_t H = head.load(std::memory_order_relaxed); // mirror
    std::size_t H0 = H;
    bool tasks_skipped = false;
    do {
        // The full fence is required to sync the store of `head` with the load of `tail` (write-read barrier)
        H = ++head;
        // The acquire load of tail is required to guarantee consistency of victim_pool
        // because the owner synchronizes task spawning via tail.
        if ((std::intptr_t)H > (std::intptr_t)(tail.load(std::memory_order_acquire))) {
            // Stealing attempt failed, deque contents has not been changed by us
            head.store( /*dead: H = */ H0, std::memory_order_relaxed );
            __TBB_ASSERT( !result, nullptr );
            goto unlock;
        }
        result = victim_pool[H-1];
        __TBB_ASSERT( !is_poisoned( result ), nullptr );

        if (result) {
            if (isolation == no_isolation || isolation == task_accessor::isolation(*result)) {
                if (!task_accessor::is_proxy_task(*result)) {
                    break;
                }
                task_proxy& tp = *static_cast<task_proxy*>(result);
                // If mailed task is likely to be grabbed by its destination thread, skip it.
                if (!task_proxy::is_shared(tp.task_and_tag) || !tp.outbox->recipient_is_idle() || a.mailbox(slot_index).recipient_is_idle()) {
                    break;
                }
            }
            // The task cannot be executed either due to isolation or proxy constraints.
            result = nullptr;
            tasks_skipped = true;
        } else if (!tasks_skipped) {
            // Cleanup the task pool from holes until a task is skipped.
            __TBB_ASSERT( H0 == H-1, nullptr );
            poison_pointer( victim_pool[H0] );
            H0 = H;
        }
    } while (!result);
    __TBB_ASSERT( result, nullptr );

    // emit "task was consumed" signal
    poison_pointer( victim_pool[H-1] );
    if (tasks_skipped) {
        // Some proxies in the task pool have been skipped. Set the stolen task to nullptr.
        victim_pool[H-1] = nullptr;
        // The release store synchronizes the victim_pool update(the store of nullptr).
        head.store( /*dead: H = */ H0, std::memory_order_release );
    }
unlock:
    unlock_task_pool(victim_pool);

#if __TBB_PREFETCHING
    __TBB_cl_evict(&victim_slot.head);
    __TBB_cl_evict(&victim_slot.tail);
#endif

    if (result && task_accessor::is_aggregation_buffer(*result)) {
        result = stealer_slot.distribute_aggregation_task(a, *static_cast<aggregation_task*>(result));
    }

    return result;
}

void arena_slot::spawn_and_notify(arena& a, d1::task& t) {
    static constexpr std::size_t aggregation_enter_threshold = 16;

    d1::task* task_to_spawn = &t;

    if (my_aggregation_buffer != nullptr) {
        std::size_t aggregation_buffer_size = my_aggregation_buffer->lock();

        if (!aggregation_buffer::is_closed(aggregation_buffer_size)) {
            if (aggregation_buffer_size == aggregation_buffer::buffer_max_size) {
                my_aggregation_buffer->unlock(aggregation_buffer_size);
            } else {
                my_aggregation_buffer->tasks[aggregation_buffer_size++] = &t;

                if (aggregation_buffer_size != 1) {
                    my_aggregation_buffer->unlock(aggregation_buffer_size);
                    return;
                }

                my_aggregation_buffer->reserve();
                my_aggregation_buffer->unlock(aggregation_buffer_size);
                task_to_spawn = my_aggregation_buffer;
                a.increase_aggregation_epoch();
                goto publish;
            }
        }

        // Closed or full buffer
        detach_aggregation_buffer();
        my_aggregation_buffer = ::new(cache_aligned_allocate(sizeof(aggregation_buffer))) aggregation_buffer(&t);
        task_to_spawn = my_aggregation_buffer;
        a.increase_aggregation_epoch();
    } else {
        // Check backlog size
        std::intptr_t T = tail.load(std::memory_order_relaxed);
        if (T - (std::intptr_t)my_cached_head >= (std::intptr_t)aggregation_enter_threshold) {
            // There is a risk of high backlog
            my_cached_head = head.load(std::memory_order_relaxed);
            if (T - (std::intptr_t)my_cached_head >= (std::intptr_t)aggregation_enter_threshold) {
                // Hit backlog confirmed: start aggregating
                my_aggregation_buffer = ::new(cache_aligned_allocate(sizeof(aggregation_buffer))) aggregation_buffer(&t);
                task_to_spawn = my_aggregation_buffer;
                a.increase_aggregation_epoch();
            }
        }
    }

publish:
    spawn(*task_to_spawn);
    a.advertise_new_work<arena::work_spawned>();
}

d1::task* arena_slot::distribute_aggregation_task(arena& a, aggregation_task& at) {
    // Upper bound of uploaded new tasks - one range task per halving and grainsize - 1 individual tasks
    constexpr std::size_t max_size = (aggregation_buffer::max_size_power - aggregation_buffer::grainsize_power) +
                                     (aggregation_buffer::grainsize - 1);
    std::size_t T = prepare_task_pool(max_size);
    std::size_t pushed = 0; // ?

    auto publish = [&] {
        if (pushed == 0) return;
        commit_spawned_tasks(T + pushed);
        if (!is_task_pool_published()) {
            publish_task_pool();
        }
        a.advertise_new_work<arena::work_spawned>();
    };

    aggregation_buffer* buffer = nullptr;
    std::size_t begin = 0, end =0;

    if (at.is_aggregation_buffer()) {
        // Initial distribution of the buffer itself
        buffer = static_cast<aggregation_buffer*>(&at);
        std::size_t buffer_size = buffer->lock();
        __TBB_ASSERT(!aggregation_buffer::is_closed(buffer_size) && buffer_size > 0, nullptr);

        if (buffer_size <= aggregation_buffer::grainsize) {
            // Copy individual tasks from the buffer
            for (std::size_t i = 0; i < buffer_size - 1; ++i) {
                task_pool_ptr[T + pushed++] = buffer->tasks[i];
            }
            d1::task* result = buffer->tasks[buffer_size - 1];

            buffer->unlock(0);
            buffer->release();
            publish();
            return result;
        }
        
        // Close the buffer
        buffer->unlock(buffer_size | aggregation_buffer::closed_bit);
        end = buffer_size;
    } else {
        // Redistribution of the buffer after halving
        buffer = at.buffer;
        begin = at.begin;
        end = at.end;
        cache_aligned_deallocate(&at); // TODO: reuse at for first halving
    }

    // Halving and distribution
    while (end - begin > aggregation_buffer::grainsize) {
        std::size_t mid = begin + (end - begin) / 2;
        buffer->reserve();
        // TODO: should we use small object pool instead?
        task_pool_ptr[T + pushed++] = ::new(cache_aligned_allocate(sizeof(aggregation_task))) aggregation_task(buffer, mid, end);
        end = mid;
    }

    // Below the grainsize - spawn individual tasks
    for (std::size_t i = begin; i < end - 1; ++i) {
        task_pool_ptr[T + pushed++] = buffer->tasks[i];
    }
    d1::task* result = buffer->tasks[end - 1];
    buffer->release();
    publish();
    return result;
}

} // namespace r1
} // namespace detail
} // namespace tbb
