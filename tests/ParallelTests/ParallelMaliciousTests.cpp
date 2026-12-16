
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_test_macros.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>

#if defined( __unix__ ) || defined( __APPLE__ )
#    include <cerrno>
#    include <csignal>
#    include <sys/socket.h>
#    include <unistd.h>
#    define CATCH_PARALLEL_MALICIOUS_POSIX 1
#else
#    define CATCH_PARALLEL_MALICIOUS_POSIX 0
#endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

#if CATCH_PARALLEL_MALICIOUS_POSIX
            namespace {

                bool parallelMaliciousEnabled() {
                    char const* value =
                        std::getenv( "CATCH_PARALLEL_FIXTURE_MALICIOUS" );
                    return value != nullptr && value[0] == '1' &&
                           value[1] == '\0';
                }

                void parallelMaliciousPrepare() {
#    if defined( SIGPIPE )
                    static_cast<void>( std::signal( SIGPIPE, SIG_IGN ) );
#    endif
                }

                bool parallelMaliciousWriteRaw( char const* data,
                                                std::size_t size ) {
                    std::size_t offset = 0;
                    while ( offset < size ) {
                        ssize_t written = 0;
#    if defined( MSG_NOSIGNAL )
                        written = ::send(
                            3, data + offset, size - offset, MSG_NOSIGNAL );
#    else
                        written = ::write( 3, data + offset, size - offset );
#    endif
                        if ( written < 0 ) {
                            if ( errno == EINTR ) { continue; }
                            return false;
                        }
                        if ( written == 0 ) { return false; }
                        offset += static_cast<std::size_t>( written );
                    }
                    return true;
                }

                void parallelMaliciousWrite( std::string const& data ) {
                    static_cast<void>(
                        parallelMaliciousWriteRaw( data.data(), data.size() ) );
                }

                std::string
                parallelMaliciousFrameHeader( std::uint8_t version,
                                              MessageType type,
                                              std::uint8_t flags,
                                              std::uint8_t reserved,
                                              std::uint32_t length ) {
                    std::string header;
                    header.push_back( static_cast<char>( version ) );
                    header.push_back( static_cast<char>(
                        static_cast<std::uint8_t>( type ) ) );
                    header.push_back( static_cast<char>( flags ) );
                    header.push_back( static_cast<char>( reserved ) );
                    for ( int byte = 0; byte < 4; ++byte ) {
                        header.push_back( static_cast<char>(
                            ( length >> ( 8 * byte ) ) & 0xffu ) );
                    }
                    return header;
                }

                void parallelMaliciousSend( MessageType type,
                                            std::string const& payload ) {
                    std::string framed;
                    appendFrames( type, StringRef( payload ), framed );
                    parallelMaliciousWrite( framed );
                }

                std::string parallelMaliciousSectionEndedPayload() {
                    PayloadWriter writer;
                    writer.string( StringRef( "malicious section" ) );
                    writer.string( StringRef( "ParallelMaliciousTests.cpp" ) );
                    writer.u64( 1 );
                    Counts counts;
                    writer.counts( counts );
                    writer.f64( 0.0 );
                    writer.boolean( false );
                    return writer.release();
                }

                std::string parallelMaliciousPartialEndedPayload() {
                    PayloadWriter writer;
                    writer.u64( 0 );
                    Totals totals;
                    writer.totals( totals );
                    writer.string( StringRef() );
                    writer.string( StringRef() );
                    writer.boolean( false );
                    return writer.release();
                }

                std::string parallelMaliciousTestCaseEndedPayload() {
                    PayloadWriter writer;
                    Totals totals;
                    writer.totals( totals );
                    writer.string( StringRef() );
                    writer.string( StringRef() );
                    writer.boolean( false );
                    return writer.release();
                }

            } // namespace
#endif

#define CATCH_PARALLEL_MALICIOUS_BEGIN()                           \
    do {                                                           \
        if ( !parallelMaliciousEnabled() ) {                       \
            SKIP( "CATCH_PARALLEL_FIXTURE_MALICIOUS is not set" ); \
        }                                                          \
        parallelMaliciousPrepare();                                \
    } while ( false )

            TEST_CASE( "malicious: garbage header", "[.malicious][garbage]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const garbage( 16, static_cast<char>( 0xFF ) );
                parallelMaliciousWrite( garbage );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: length 0xFFFFFFFF",
                       "[.malicious][length]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const frame =
                    parallelMaliciousFrameHeader( kProtocolVersion,
                                                  MessageType::TestCaseStarting,
                                                  0,
                                                  0,
                                                  0xFFFFFFFFu );
                parallelMaliciousWrite( frame );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: version 2", "[.malicious][version]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const frame = parallelMaliciousFrameHeader(
                    2, MessageType::TestCaseStarting, 0, 0, 0 );
                parallelMaliciousWrite( frame );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: reserved nonzero",
                       "[.malicious][reserved]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const frame = parallelMaliciousFrameHeader(
                    kProtocolVersion, MessageType::TestCaseStarting, 0, 1, 0 );
                parallelMaliciousWrite( frame );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: truncated payload then exit",
                       "[.malicious][truncated]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const header = parallelMaliciousFrameHeader(
                    kProtocolVersion,
                    MessageType::TestCasePartialEnded,
                    0,
                    0,
                    64 );
                std::string bytes = header;
                bytes.append( 4, 'x' );
                parallelMaliciousWrite( bytes );
                std::_Exit( 0 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: forged TestEnd wrong index",
                       "[.malicious][testend]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string outgoing;
                std::string const sectionEnded =
                    parallelMaliciousSectionEndedPayload();
                appendFrames( MessageType::SectionEnded,
                              StringRef( sectionEnded ),
                              outgoing );
                std::string const partialEnded =
                    parallelMaliciousPartialEndedPayload();
                appendFrames( MessageType::TestCasePartialEnded,
                              StringRef( partialEnded ),
                              outgoing );
                std::string const testCaseEnded =
                    parallelMaliciousTestCaseEndedPayload();
                appendFrames( MessageType::TestCaseEnded,
                              StringRef( testCaseEnded ),
                              outgoing );
                TestEndMessage testEnd;
                testEnd.registryIndex =
                    std::numeric_limits<std::uint64_t>::max();
                std::string const testEndPayload = encode( testEnd );
                appendFrames( MessageType::TestEnd,
                              StringRef( testEndPayload ),
                              outgoing );
                parallelMaliciousWrite( outgoing );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: unbalanced SectionEnded",
                       "[.malicious][sectionended]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const payload =
                    parallelMaliciousSectionEndedPayload();
                std::string outgoing;
                appendFrames(
                    MessageType::SectionEnded, StringRef( payload ), outgoing );
                appendFrames(
                    MessageType::SectionEnded, StringRef( payload ), outgoing );
                parallelMaliciousWrite( outgoing );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: parent to child Welcome",
                       "[.malicious][welcome]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                WelcomeMessage welcome;
                welcome.rngSeed = 1;
                std::string const payload = encode( welcome );
                parallelMaliciousSend( MessageType::Welcome, payload );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: 300 MiB logical message",
                       "[.malicious][huge]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                std::string const header = parallelMaliciousFrameHeader(
                    kProtocolVersion,
                    MessageType::TestCasePartialEnded,
                    kFlagMore,
                    0,
                    kMaxFramePayload );
                std::string const payload(
                    static_cast<std::size_t>( kMaxFramePayload ), 'm' );
                constexpr std::size_t frameCount = 300;
                for ( std::size_t frame = 0; frame < frameCount; ++frame ) {
                    if ( !parallelMaliciousWriteRaw( header.data(),
                                                     header.size() ) ) {
                        break;
                    }
                    if ( !parallelMaliciousWriteRaw( payload.data(),
                                                     payload.size() ) ) {
                        break;
                    }
                }
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious: close control fd", "[.malicious][close]" ) {
#if CATCH_PARALLEL_MALICIOUS_POSIX
                CATCH_PARALLEL_MALICIOUS_BEGIN();
                ::close( 3 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "malicious passing alpha", "[passing]" ) {
                CHECK( 1 == 1 );
            }

            TEST_CASE( "malicious passing beta", "[passing]" ) {
                CHECK( 2 == 2 );
            }

            TEST_CASE( "malicious passing gamma", "[passing]" ) {
                CHECK( 3 == 3 );
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
