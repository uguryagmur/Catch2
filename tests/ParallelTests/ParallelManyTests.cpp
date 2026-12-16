
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_test_macros.hpp>

#include <cstdio>

namespace {

    void manyPassingTest() { CHECK( true ); }

    void manyFailingTest() { CHECK( 1 == 2 ); }

    struct ManyTestsRegistrar {
        ManyTestsRegistrar() {
            for ( int i = 0; i < 2000; ++i ) {
                char name[64];
                std::snprintf( name, sizeof( name ), "many passing %04d", i );
                REGISTER_TEST_CASE( manyPassingTest, name, "[many][passing]" );
            }
            REGISTER_TEST_CASE( manyFailingTest, "many failing", "[many]" );
        }
    };

    CATCH_INTERNAL_START_WARNINGS_SUPPRESSION
    CATCH_INTERNAL_SUPPRESS_GLOBALS_WARNINGS
    const ManyTestsRegistrar manyTestsRegistrar;
    CATCH_INTERNAL_STOP_WARNINGS_SUPPRESSION

} // namespace
