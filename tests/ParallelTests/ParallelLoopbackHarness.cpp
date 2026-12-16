
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_config.hpp>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_spec.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>
#include <catch2/internal/catch_context.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_record.hpp>
#include <catch2/internal/catch_parallel_replay.hpp>
#include <catch2/internal/catch_run_context.hpp>
#include <catch2/internal/catch_stdstreams.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <vector>

#include "ParallelHarnessCommon.hpp"

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {

                class LoopbackMessageSink final : public IMessageSink {
                public:
                    void send( MessageType type,
                               std::string&& payload ) override {
                        m_messages.push_back(
                            Message{ type, CATCH_MOVE( payload ) } );
                    }

                    std::vector<Message>& messages() { return m_messages; }

                private:
                    std::vector<Message> m_messages;
                };

            } // namespace

            static int runLoopback( int argc, char const* const* argv ) {
                Catch::Session session;
                int const applyResult = session.applyCommandLine( argc, argv );
                if ( applyResult != 0 ) { return applyResult; }

                auto const& configData = session.configData();
                if ( configData.showHelp || configData.libIdentify ) {
                    return 0;
                }
                if ( configData.shardIndex >= configData.shardCount ) {
                    Catch::cerr()
                        << "The shard count (" << configData.shardCount
                        << ") must be greater than the shard index ("
                        << configData.shardIndex << ")\n"
                        << std::flush;
                    return Catch::UnspecifiedErrorExitCode;
                }

                Catch::Config& config = session.config();
                Catch::getCurrentMutableContext().setConfig( &config );

                Catch::IEventListenerPtr reporter;
                CATCH_TRY {
                    reporter = ParallelHarness::makeHarnessReporter( config );
                }
#if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
                catch ( std::exception& ex ) {
                    Catch::cerr()
                        << "Error when creating reporter: " << ex.what() << '\n'
                        << std::flush;
                    return Catch::ReporterConstructionErrorExitCode;
                }
#endif

                auto const& invalidSpecs = config.testSpec().getInvalidSpecs();
                if ( !invalidSpecs.empty() ) {
                    for ( auto const& spec : invalidSpecs ) {
                        reporter->reportInvalidTestSpec( spec );
                    }
                    return Catch::InvalidTestSpecExitCode;
                }

                std::vector<Catch::TestCaseHandle const*> list;
                Catch::TestSpec::Matches matches;
                ParallelHarness::buildHarnessTestList( config, list, matches );

                seedRng( config );

                ReplayEngine engine( CATCH_MOVE( reporter ), config );
                engine.runStarting();
                engine.setRunList( list );

                std::vector<std::uint64_t> registryIndices;
                std::string indexError;
                auto const& registrationOrder =
                    Catch::getRegistryHub().getTestCaseRegistry().getAllTests();
                if ( !toRegistryIndices( list,
                                         registrationOrder,
                                         registryIndices,
                                         indexError ) ) {
                    Catch::cerr() << indexError << '\n' << std::flush;
                    return Catch::UnspecifiedErrorExitCode;
                }

                for ( std::size_t i = 0; i < list.size(); ++i ) {
                    LoopbackMessageSink sink;
                    {
                        auto recordingReporter =
                            Catch::Detail::make_unique<RecordingReporter>(
                                &config,
                                engine.reporterPreferences(),
                                sink,
                                registryIndices[i] );
                        RunContext context( &config,
                                            CATCH_MOVE( recordingReporter ) );
                        context.runTest( *list[i] );
                    }

                    RecordAssembler assembler( i, registryIndices[i] );
                    bool complete = false;
                    for ( auto& message : sink.messages() ) {
                        auto const status =
                            assembler.add( CATCH_MOVE( message ) );
                        if ( status == RecordAssembler::Status::Error ) {
                            Catch::cerr() << "Loopback record error for test '"
                                          << list[i]->getTestCaseInfo().name
                                          << "': " << assembler.error() << '\n'
                                          << std::flush;
                            return Catch::UnspecifiedErrorExitCode;
                        }
                        if ( status == RecordAssembler::Status::Complete ) {
                            complete = true;
                        }
                    }
                    if ( !complete ) {
                        Catch::cerr() << "Loopback record for test '"
                                      << list[i]->getTestCaseInfo().name
                                      << "' did not complete\n"
                                      << std::flush;
                        return Catch::UnspecifiedErrorExitCode;
                    }

                    engine.replay( assembler.release() );
                }

                bool hadUnmatched = false;
                for ( auto const& match : matches ) {
                    if ( match.tests.empty() ) {
                        hadUnmatched = true;
                        engine.noMatchingTestCases( match.name );
                    }
                }

                engine.runEnded();
                return ParallelHarness::harnessExitCode(
                    engine.exitCodeTotals(), hadUnmatched, config );
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

int main( int argc, char* argv[] ) {
    if ( argc > 1 && std::string( argv[1] ) == "--loopback" ) {
        std::vector<char const*> stripped;
        stripped.reserve( static_cast<std::size_t>( argc - 1 ) );
        stripped.push_back( argv[0] );
        for ( int i = 2; i < argc; ++i ) {
            stripped.push_back( argv[i] );
        }
        return Catch::Detail::Parallel::runLoopback(
            static_cast<int>( stripped.size() ), stripped.data() );
    }

    return Catch::Session().run( argc, argv );
}
