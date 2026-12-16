
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_config.hpp>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/internal/catch_reporter_spec_parser.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
                char const* const kFixtureMainModeEnv =
                    "PARALLEL_FIXTURE_MAIN_MODE";
                char const* const kWorkerEnvVar =
                    "CATCH2_INTERNAL_PARALLEL_WORKER";

                std::string basenameOf( char const* path ) {
                    if ( path == nullptr ) { return {}; }
                    std::string value( path );
                    std::size_t const slash = value.find_last_of( "/\\" );
                    if ( slash == std::string::npos ) { return value; }
                    return value.substr( slash + 1 );
                }

                void customMainExtraTest() {}
            } // namespace

            static int runCustomMain( int argc, char* argv[] ) {
                char const* const modeValue =
                    std::getenv( kFixtureMainModeEnv );
                std::string const mode =
                    modeValue != nullptr ? modeValue : "argv";

                if ( mode == "argv" ) {
                    return Catch::Session().run( argc, argv );
                }

                if ( mode == "programmatic" ) {
                    Catch::Session session;
                    session.configData().processName =
                        basenameOf( argc > 0 ? argv[0] : nullptr );
                    session.configData().parallelWorkers = 2;
                    session.configData().parallelMode =
                        Catch::ParallelMode::Processes;
                    session.configData().showSuccessfulTests = true;
                    session.configData().rngSeed = 99;
                    session.configData().testsOrTags = { "[passing]" };
                    session.configData().reporterSpecifications = {
                        Catch::ReporterSpec{ "xml", {}, {}, {}, {} } };
                    return session.run();
                }

                if ( mode == "no-run" ) {
                    if ( std::getenv( kWorkerEnvVar ) != nullptr ) { return 0; }
                    return Catch::Session().run( argc, argv );
                }

                if ( mode == "hang-before-run" ) {
                    if ( std::getenv( kWorkerEnvVar ) != nullptr ) {
                        std::this_thread::sleep_for(
                            std::chrono::seconds( 30 ) );
                        return 0;
                    }
                    return Catch::Session().run( argc, argv );
                }

                if ( mode == "mismatch" ) {
                    if ( std::getenv( kWorkerEnvVar ) != nullptr ) {
                        REGISTER_TEST_CASE( customMainExtraTest,
                                            "custom main: extra worker test",
                                            "[custom-main-extra]" );
                    }
                    return Catch::Session().run( argc, argv );
                }

                if ( mode == "side-effect" ) {
                    std::cerr << "MAIN-SIDE-EFFECT\n" << std::flush;
                    return Catch::Session().run( argc, argv );
                }

                std::cerr << "Unknown PARALLEL_FIXTURE_MAIN_MODE '" << mode
                          << "'\n";
                return 1;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

int main( int argc, char* argv[] ) {
    return Catch::Detail::Parallel::runCustomMain( argc, argv );
}
