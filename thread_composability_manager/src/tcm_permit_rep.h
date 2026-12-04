/*
   Copyright (c) 2024 Intel Corporation
   Copyright (c) 2026 UXL Foundation Contributors

   SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
*/

#ifndef __TCM_PERMIT_REP_HEADER
#define __TCM_PERMIT_REP_HEADER

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stack>
#include <type_traits>

#include "tcm/types.h"

namespace tcm {
namespace internal {

constexpr uint8_t cache_line_size = 64;

typedef uint32_t permit_id_t;

struct thread_data_t {
  // Ring buffer of permits this thread has been once registered with. Used only by the owning
  // thread.
  static constexpr uint8_t seen_size = cache_line_size / sizeof(permit_id_t);
  alignas(cache_line_size) permit_id_t seen[seen_size] = {0}; // Occupy not more than a cache line
  uint8_t seen_position{0};

  std::mutex mutex;
  std::stack<permit_id_t> permits; // Permits with which a thread is registered.
};

struct thread_owning_data_t {
  std::mutex mutex;

  // Weak ownership helps to avoid extra work for exited threads.
  std::deque<std::weak_ptr<thread_data_t>> thread_data;
};

} // namespace internal
} // namespace tcm

struct tcm_permit_data_t {
  tcm_client_id_t client_id;
  std::atomic<uint32_t>* concurrency;
  tcm_cpu_mask_t* cpu_mask;
  uint32_t size;
  std::atomic<tcm_permit_state_t> state;
  tcm_permit_flags_t flags;
  uint32_t tcm_epoch_snapshot; // Updated whenever this permit asks for resources by itself (via
                               // request permit or activate)

  std::atomic<bool> is_nested; // Indicates whether this permit is nested
  std::atomic<uint32_t> inherited_concurrency_idx; // Index of constraint where inherited
                                                   // concurrency will be stored

  tcm::internal::thread_owning_data_t threads_data; // Holds data of the threads that have been
                                                    // registered with the permit
};

extern "C" {

typedef uint32_t tcm_permit_epoch_t;

struct tcm_permit_rep_t {
  const tcm::internal::permit_id_t permit_id{0}; // Unique permit identifier
  std::atomic<tcm_permit_epoch_t> epoch{0};
  tcm_permit_request_t request{}; // Holds latest corresponding request
  tcm_permit_data_t data{};
  void* callback_arg{};
};

} // extern "C"

#endif // __TCM_PERMIT_REP_HEADER
