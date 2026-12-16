
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_singletons.hpp>

#if defined( CATCH_CONFIG_PARALLEL_THREADS )
#    include <mutex>
#endif

#include <vector>

namespace Catch {

    namespace {
        static auto getSingletons() -> std::vector<ISingleton*>*& {
            static std::vector<ISingleton*>* g_singletons = nullptr;
            if( !g_singletons )
                g_singletons = new std::vector<ISingleton*>();
            return g_singletons;
        }
#if defined( CATCH_CONFIG_PARALLEL_THREADS )
        static auto getSingletonsMutex() -> std::mutex& {
            // Leaked on purpose: with libc++ std::mutex has a non-trivial
            // destructor, and the mutex must outlive cleanupSingletons().
            static std::mutex* mutex = new std::mutex();
            return *mutex;
        }
#endif
    }

    ISingleton::~ISingleton() = default;

    void addSingleton(ISingleton* singleton ) {
#if defined( CATCH_CONFIG_PARALLEL_THREADS )
        std::lock_guard<std::mutex> lock( getSingletonsMutex() );
#endif
        getSingletons()->push_back( singleton );
    }
    void cleanupSingletons() {
#if defined( CATCH_CONFIG_PARALLEL_THREADS )
        std::vector<ISingleton*> singletonsToDelete;
        {
            std::lock_guard<std::mutex> lock( getSingletonsMutex() );
            auto& singletons = getSingletons();
            singletonsToDelete.swap( *singletons );
            delete singletons;
            singletons = nullptr;
        }
        for( auto singleton : singletonsToDelete )
            delete singleton;
#else
        auto& singletons = getSingletons();
        for( auto singleton : *singletons )
            delete singleton;
        delete singletons;
        singletons = nullptr;
#endif
    }

} // namespace Catch
