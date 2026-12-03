/*
    Copyright (c) 2026 UXL Foundation Contributors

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

//! \file reentrant_init_fake_malloc.cpp
//! \brief Stand-in for the tbbmalloc library used by test_allocator_reentrant_init

#if __linux__

#include "oneapi/tbb/cache_aligned_allocator.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>

// The library is loaded by TBB in place of the real tbbmalloc (see test/CMakeLists.txt). It exports the four entry
// points TBB looks up, backed by malloc/free, and aborts if it is asked to release a block it did not hand out.
namespace {
std::mutex blocks_mutex;
std::set<void*>& blocks() {
    static std::set<void*> live;
    return live;
}
void* track(void* p) {
    std::lock_guard<std::mutex> lock(blocks_mutex);
    if (p) blocks().insert(p);
    return p;
}
void untrack(void* p) {
    if (!p) return;
    std::lock_guard<std::mutex> lock(blocks_mutex);
    if (blocks().erase(p) == 0) {
        std::fprintf(stderr, "fake tbbmalloc: asked to free a block it did not allocate\n");
        std::abort();
    }
}
} // namespace

#define FAKE_EXPORT __attribute__((visibility("default")))

extern "C" {
FAKE_EXPORT void* scalable_malloc(std::size_t size) { return track(std::malloc(size)); }
FAKE_EXPORT void scalable_free(void* p) { untrack(p); std::free(p); }
FAKE_EXPORT void* scalable_aligned_malloc(std::size_t size, std::size_t alignment) {
    void* p = nullptr;
    return track(posix_memalign(&p, alignment, size) == 0 ? p : nullptr);
}
FAKE_EXPORT void scalable_aligned_free(void* p) { untrack(p); std::free(p); }

// Block allocated through TBB while this library was being loaded.
FAKE_EXPORT void* reentrant_init_block = nullptr;
FAKE_EXPORT void release_reentrant_init_block() {
    tbb::cache_aligned_allocator<int>().deallocate(static_cast<int*>(reentrant_init_block), 16);
    reentrant_init_block = nullptr;
}
}

// Runs inside TBB's dlopen of the allocator library, i.e. while the one-time allocator initialization is in progress.
// Some loaders (QNX 8.0) run such constructors of other libraries at this point; glibc does not, so the test
// supplies one here.
__attribute__((constructor)) static void allocate_during_load() {
    reentrant_init_block = tbb::cache_aligned_allocator<int>().allocate(16);
}

#endif // __linux__
