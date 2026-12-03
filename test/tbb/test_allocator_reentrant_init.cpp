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

//! \file test_allocator_reentrant_init.cpp
//! \brief Test for [memory_allocation] specification

#include "common/test.h"

#if __linux__

#include "oneapi/tbb/cache_aligned_allocator.h"
#include "oneapi/tbb/tbb_allocator.h"

#include <dlfcn.h>

// The test runs with LD_LIBRARY_PATH pointing at a directory that holds reentrant_init_fake_malloc.cpp built under the
// name of the allocator library, so TBB loads it instead of tbbmalloc (see test/CMakeLists.txt). Its constructor
// allocates through TBB while TBB is still inside its one-time initialization. On the same thread this used to wait
// forever for the initialization to finish; ctest's timeout turns that into a failure.

//! \brief \ref error_guessing
TEST_CASE("Allocation from a constructor of the allocator library during initialization") {
    // The first allocation through TBB in this process triggers the initialization.
    tbb::cache_aligned_allocator<int> allocator;
    int* p = allocator.allocate(16);

    void* fake = dlopen(FAKE_MALLOCLIB_NAME, RTLD_LAZY | RTLD_NOLOAD);
    REQUIRE_MESSAGE(fake, "TBB did not load the stand-in allocator library; the test does not exercise what it should");
    void* block = dlsym(fake, "reentrant_init_block");
    REQUIRE(block);
    REQUIRE(*static_cast<void**>(block) != nullptr);

    // The block made during initialization must be released by the allocator that produced it. The stand-in library
    // aborts if it is handed a block it did not allocate.
    using release_t = void (*)();
    release_t release = reinterpret_cast<release_t>(dlsym(fake, "release_reentrant_init_block"));
    REQUIRE(release);
    release();

    allocator.deallocate(p, 16);
    tbb::tbb_allocator<int> tbb_alloc;
    int* q = tbb_alloc.allocate(8);
    tbb_alloc.deallocate(q, 8);
    dlclose(fake);
}

#endif // __linux__
