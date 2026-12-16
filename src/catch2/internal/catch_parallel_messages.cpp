
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_enforce.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>

#include <limits>
#include <unordered_map>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
                constexpr std::uint64_t kParallelFnvOffset =
                    14695981039346656037ull;
                constexpr std::uint64_t kParallelFnvPrime = 1099511628211ull;
                // Minimum encoded size of a MessageInfo written by
                // encodeAssertionEnded: macro and message strings (4 bytes
                // each), source line file string (4 bytes) + line (8 bytes),
                // i32 type (4 bytes) and u32 sequence (4 bytes).
                constexpr std::size_t kParallelMessageInfoMinSize = 28;
                // Minimum encoded PathFilter written by encode(WelcomeMessage):
                // u8 type + empty filter string.
                constexpr std::size_t kParallelPathFilterMinSize = 5;
                // Size of one benchmark sample written by encodeBenchmarkEnded.
                constexpr std::size_t kParallelSampleMinSize = 8;
                // Fixed prefix of encode(WelcomeMessage) before the path filter
                // count: u32 seed, 4 bools, u32 warnings, 2 bools, 2 u32
                // settings, f64 confidence interval and i64 warmup time.
                constexpr std::size_t kParallelWelcomeFixedSize = 38;
                // Decoders only reserve a small fixed number of vector slots up
                // front and let the vector grow as elements actually decode.
                constexpr std::size_t kParallelMaxReserveCount = 1024;

                std::size_t
                parallelStringEncodedSize( std::string const& value ) {
                    return 4 + value.size();
                }

                std::size_t parallelSourceLineEncodedSize(
                    RecordedSourceLine const& line ) {
                    return parallelStringEncodedSize( line.file ) + 8;
                }

                // Must match the fields written by parallelWriteAssertionInfo.
                std::size_t parallelAssertionInfoEncodedSize(
                    RecordedAssertionInfo const& info ) {
                    return parallelStringEncodedSize( info.macroName ) +
                           parallelSourceLineEncodedSize( info.lineInfo ) +
                           parallelStringEncodedSize(
                               info.capturedExpression ) +
                           4;
                }

                // Must match the fields written by
                // parallelWriteBenchmarkInfo: name string, f64, i32, u32, u32,
                // f64, f64.
                std::size_t parallelBenchmarkInfoEncodedSize(
                    RecordedBenchmarkInfo const& info ) {
                    return parallelStringEncodedSize( info.name ) + 8 + 4 + 4 +
                           4 + 8 + 8;
                }

                std::size_t parallelReserveCount( std::uint32_t count ) {
                    return count < kParallelMaxReserveCount
                               ? static_cast<std::size_t>( count )
                               : kParallelMaxReserveCount;
                }

                std::size_t parallelRemainingBytes( std::size_t payloadSize,
                                                    std::size_t consumed ) {
                    return consumed <= payloadSize ? payloadSize - consumed : 0;
                }

                void parallelHashBytes( std::uint64_t& hash,
                                        char const* data,
                                        std::size_t size ) {
                    for ( std::size_t i = 0; i < size; ++i ) {
                        hash ^= static_cast<unsigned char>( data[i] );
                        hash *= kParallelFnvPrime;
                    }
                }

                void parallelHashString( std::uint64_t& hash,
                                         StringRef value ) {
                    parallelHashBytes( hash, value.data(), value.size() );
                    char const nul = '\0';
                    parallelHashBytes( hash, &nul, 1 );
                }

                bool parallelCheckPayloadSize( StringRef payload,
                                               std::string& error ) {
                    if ( static_cast<std::uint64_t>( payload.size() ) >
                         kMaxMessageBytes ) {
                        error = "message payload exceeds maximum size";
                        return false;
                    }
                    return true;
                }

                bool parallelFinishReader( PayloadReader const& reader,
                                           std::string& error ) {
                    if ( !reader.ok() ) {
                        error = reader.error();
                        return false;
                    }
                    if ( !reader.atEnd() ) {
                        error = "trailing bytes in payload";
                        return false;
                    }
                    return true;
                }

                bool parallelIsKnownResultType( std::int32_t raw ) {
                    switch ( raw ) {
                    case ResultWas::Unknown:
                    case ResultWas::Ok:
                    case ResultWas::Info:
                    case ResultWas::Warning:
                    case ResultWas::ExplicitSkip:
                    case ResultWas::ExpressionFailed:
                    case ResultWas::ExplicitFailure:
                    case ResultWas::Exception:
                    case ResultWas::ThrewException:
                    case ResultWas::DidntThrowException:
                    case ResultWas::FatalErrorCondition:
                        return true;
                    default:
                        return false;
                    }
                }

                bool parallelIsValidDisposition( std::uint32_t raw ) {
                    constexpr std::uint32_t knownMask =
                        static_cast<std::uint32_t>(
                            ResultDisposition::Normal |
                            ResultDisposition::ContinueOnFailure |
                            ResultDisposition::FalseTest |
                            ResultDisposition::SuppressFail );
                    return ( raw & ~knownMask ) == 0;
                }

                void parallelWriteSourceLineInfo( PayloadWriter& writer,
                                                  SourceLineInfo const& info ) {
                    writer.string( info.file ? StringRef( info.file )
                                             : StringRef() );
                    writer.u64( static_cast<std::uint64_t>( info.line ) );
                }

                bool parallelReadSourceLine( PayloadReader& reader,
                                             RecordedSourceLine& out ) {
                    return reader.string( out.file ) && reader.u64( out.line );
                }

                void parallelWriteAssertionInfo( PayloadWriter& writer,
                                                 AssertionInfo const& info ) {
                    writer.string( info.macroName );
                    parallelWriteSourceLineInfo( writer, info.lineInfo );
                    writer.string( info.capturedExpression );
                    writer.u32(
                        static_cast<std::uint32_t>( info.resultDisposition ) );
                }

                bool parallelReadAssertionInfo( PayloadReader& reader,
                                                RecordedAssertionInfo& out,
                                                std::string& error ) {
                    if ( !reader.string( out.macroName ) ||
                         !parallelReadSourceLine( reader, out.lineInfo ) ||
                         !reader.string( out.capturedExpression ) ||
                         !reader.u32( out.resultDisposition ) ) {
                        error = reader.error();
                        return false;
                    }
                    if ( !parallelIsValidDisposition(
                             out.resultDisposition ) ) {
                        error = "invalid ResultDisposition flags";
                        return false;
                    }
                    return true;
                }

                void parallelWriteBenchmarkInfo( PayloadWriter& writer,
                                                 BenchmarkInfo const& info ) {
                    writer.string( StringRef( info.name ) );
                    writer.f64( info.estimatedDuration );
                    writer.i32( static_cast<std::int32_t>( info.iterations ) );
                    writer.u32( static_cast<std::uint32_t>( info.samples ) );
                    writer.u32( static_cast<std::uint32_t>( info.resamples ) );
                    writer.f64( info.clockResolution );
                    writer.f64( info.clockCost );
                }

                bool parallelReadBenchmarkInfo( PayloadReader& reader,
                                                RecordedBenchmarkInfo& out ) {
                    return reader.string( out.name ) &&
                           reader.f64AllowNonFinite( out.estimatedDuration ) &&
                           reader.i32( out.iterations ) &&
                           reader.u32( out.samples ) &&
                           reader.u32( out.resamples ) &&
                           reader.f64AllowNonFinite( out.clockResolution ) &&
                           reader.f64AllowNonFinite( out.clockCost );
                }
            } // namespace

            std::string encodeTestCaseStarting() { return {}; }

            std::string encodeTestCasePartialStarting( std::uint64_t part ) {
                PayloadWriter writer;
                writer.u64( part );
                return writer.release();
            }

            std::string
            encodeSectionStarting( SectionInfo const& sectionInfo ) {
                PayloadWriter writer;
                writer.string( StringRef( sectionInfo.name ) );
                parallelWriteSourceLineInfo( writer, sectionInfo.lineInfo );
                return writer.release();
            }

            std::string
            encodeAssertionStarting( AssertionInfo const& assertionInfo ) {
                PayloadWriter writer;
                parallelWriteAssertionInfo( writer, assertionInfo );
                return writer.release();
            }

            std::string
            encodeAssertionEnded( AssertionStats const& assertionStats ) {
                PayloadWriter writer;
                AssertionResult const& result = assertionStats.assertionResult;
                parallelWriteAssertionInfo( writer, result.m_info );
                writer.i32(
                    static_cast<std::int32_t>( result.getResultType() ) );
                writer.string( result.getMessage() );
                bool const hasExpanded = result.hasExpression();
                writer.boolean( hasExpanded );
                std::string expanded;
                if ( hasExpanded ) {
                    expanded = result.getExpandedExpression();
                }
                writer.string( StringRef( expanded ) );
                CATCH_ENFORCE(
                    assertionStats.infoMessages.size() <=
                        std::numeric_limits<std::uint32_t>::max(),
                    "assertion info message count does not fit u32" );
                writer.u32( static_cast<std::uint32_t>(
                    assertionStats.infoMessages.size() ) );
                for ( MessageInfo const& info : assertionStats.infoMessages ) {
                    writer.string( info.macroName );
                    writer.string( StringRef( info.message ) );
                    parallelWriteSourceLineInfo( writer, info.lineInfo );
                    writer.i32( static_cast<std::int32_t>( info.type ) );
                    writer.u32( static_cast<std::uint32_t>( info.sequence ) );
                }
                writer.totals( assertionStats.totals );
                return writer.release();
            }

            std::string encodeSectionEnded( SectionStats const& sectionStats ) {
                PayloadWriter writer;
                writer.string( StringRef( sectionStats.sectionInfo.name ) );
                parallelWriteSourceLineInfo(
                    writer, sectionStats.sectionInfo.lineInfo );
                writer.counts( sectionStats.assertions );
                writer.f64( sectionStats.durationInSeconds );
                writer.boolean( sectionStats.missingAssertions );
                return writer.release();
            }

            std::string
            encodeTestCasePartialEnded( TestCaseStats const& testCaseStats,
                                        std::uint64_t part ) {
                PayloadWriter writer;
                writer.u64( part );
                writer.totals( testCaseStats.totals );
                writer.string( StringRef( testCaseStats.stdOut ) );
                writer.string( StringRef( testCaseStats.stdErr ) );
                writer.boolean( testCaseStats.aborting );
                return writer.release();
            }

            std::string
            encodeTestCaseEnded( TestCaseStats const& testCaseStats ) {
                PayloadWriter writer;
                writer.totals( testCaseStats.totals );
                writer.string( StringRef( testCaseStats.stdOut ) );
                writer.string( StringRef( testCaseStats.stdErr ) );
                writer.boolean( testCaseStats.aborting );
                return writer.release();
            }

            std::string encodeBenchmarkPreparing( StringRef benchmarkName ) {
                PayloadWriter writer;
                writer.string( benchmarkName );
                return writer.release();
            }

            std::string
            encodeBenchmarkStarting( BenchmarkInfo const& benchmarkInfo ) {
                PayloadWriter writer;
                parallelWriteBenchmarkInfo( writer, benchmarkInfo );
                return writer.release();
            }

            std::string
            encodeBenchmarkEnded( BenchmarkStats<> const& benchmarkStats ) {
                PayloadWriter writer;
                parallelWriteBenchmarkInfo( writer, benchmarkStats.info );
                CATCH_ENFORCE( benchmarkStats.samples.size() <=
                                   std::numeric_limits<std::uint32_t>::max(),
                               "benchmark sample count does not fit u32" );
                writer.u32( static_cast<std::uint32_t>(
                    benchmarkStats.samples.size() ) );
                for ( Benchmark::FDuration const& sample :
                      benchmarkStats.samples ) {
                    writer.f64( sample.count() );
                }
                writer.f64( benchmarkStats.mean.point.count() );
                writer.f64( benchmarkStats.mean.lower_bound.count() );
                writer.f64( benchmarkStats.mean.upper_bound.count() );
                writer.f64( benchmarkStats.mean.confidence_interval );
                writer.f64( benchmarkStats.standardDeviation.point.count() );
                writer.f64(
                    benchmarkStats.standardDeviation.lower_bound.count() );
                writer.f64(
                    benchmarkStats.standardDeviation.upper_bound.count() );
                writer.f64(
                    benchmarkStats.standardDeviation.confidence_interval );
                writer.i32( static_cast<std::int32_t>(
                    benchmarkStats.outliers.samples_seen ) );
                writer.i32( static_cast<std::int32_t>(
                    benchmarkStats.outliers.low_severe ) );
                writer.i32( static_cast<std::int32_t>(
                    benchmarkStats.outliers.low_mild ) );
                writer.i32( static_cast<std::int32_t>(
                    benchmarkStats.outliers.high_mild ) );
                writer.i32( static_cast<std::int32_t>(
                    benchmarkStats.outliers.high_severe ) );
                writer.f64( benchmarkStats.outlierVariance );
                return writer.release();
            }

            std::string encodeBenchmarkFailed( StringRef error ) {
                PayloadWriter writer;
                writer.string( error );
                return writer.release();
            }

            std::string encodeFatalErrorEncountered( StringRef error ) {
                PayloadWriter writer;
                writer.string( error );
                return writer.release();
            }

            bool decodeEvent( Message const& msg,
                              RecordedEvent& out,
                              std::string& error ) {
                if ( !isEventType( msg.type ) ) {
                    error = "message is not an event type";
                    return false;
                }
                if ( !parallelCheckPayloadSize( StringRef( msg.payload ),
                                                error ) ) {
                    return false;
                }
                PayloadReader reader( StringRef( msg.payload ) );
                RecordedEvent decoded;
                decoded.type = msg.type;

                switch ( msg.type ) {
                case MessageType::TestCaseStarting:
                    break;
                case MessageType::TestCasePartialStarting:
                    if ( !reader.u64( decoded.partNumber ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::SectionStarting:
                    if ( !reader.string( decoded.text ) ||
                         !parallelReadSourceLine( reader, decoded.lineInfo ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::AssertionStarting:
                    if ( !parallelReadAssertionInfo(
                             reader, decoded.assertionInfo, error ) ) {
                        return false;
                    }
                    break;
                case MessageType::AssertionEnded: {
                    if ( !parallelReadAssertionInfo(
                             reader, decoded.assertionInfo, error ) ) {
                        return false;
                    }
                    std::int32_t resultType = 0;
                    if ( !reader.i32( resultType ) ) {
                        error = reader.error();
                        return false;
                    }
                    if ( !parallelIsKnownResultType( resultType ) ) {
                        error = "invalid ResultWas::OfType value";
                        return false;
                    }
                    decoded.resultType = resultType;
                    if ( !reader.string( decoded.message ) ||
                         !reader.boolean( decoded.hasExpandedExpression ) ||
                         !reader.string( decoded.expandedExpression ) ) {
                        error = reader.error();
                        return false;
                    }
                    std::uint32_t infoCount = 0;
                    if ( !reader.u32( infoCount ) ) {
                        error = reader.error();
                        return false;
                    }
                    std::size_t const consumed =
                        parallelAssertionInfoEncodedSize(
                            decoded.assertionInfo ) +
                        4 + parallelStringEncodedSize( decoded.message ) + 1 +
                        parallelStringEncodedSize(
                            decoded.expandedExpression ) +
                        4;
                    std::size_t const remaining =
                        parallelRemainingBytes( msg.payload.size(), consumed );
                    if ( static_cast<std::uint64_t>( infoCount ) *
                             kParallelMessageInfoMinSize >
                         remaining ) {
                        error = "message info count exceeds payload";
                        return false;
                    }
                    decoded.infoMessages.reserve(
                        parallelReserveCount( infoCount ) );
                    for ( std::uint32_t i = 0; i < infoCount; ++i ) {
                        RecordedMessageInfo info;
                        std::int32_t messageType = 0;
                        if ( !reader.string( info.macroName ) ||
                             !reader.string( info.message ) ||
                             !parallelReadSourceLine( reader, info.lineInfo ) ||
                             !reader.i32( messageType ) ||
                             !reader.u32( info.sequence ) ) {
                            error = reader.error();
                            return false;
                        }
                        if ( !parallelIsKnownResultType( messageType ) ) {
                            error = "invalid ResultWas::OfType value";
                            return false;
                        }
                        info.type = messageType;
                        decoded.infoMessages.push_back( CATCH_MOVE( info ) );
                    }
                    if ( !reader.totals( decoded.totals ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                }
                case MessageType::SectionEnded:
                    if ( !reader.string( decoded.text ) ||
                         !parallelReadSourceLine( reader, decoded.lineInfo ) ||
                         !reader.counts( decoded.sectionAssertions ) ||
                         !reader.f64( decoded.durationInSeconds ) ||
                         !reader.boolean( decoded.missingAssertions ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::TestCasePartialEnded:
                    if ( !reader.u64( decoded.partNumber ) ||
                         !reader.totals( decoded.totals ) ||
                         !reader.string( decoded.stdOut ) ||
                         !reader.string( decoded.stdErr ) ||
                         !reader.boolean( decoded.aborting ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::TestCaseEnded:
                    if ( !reader.totals( decoded.totals ) ||
                         !reader.string( decoded.stdOut ) ||
                         !reader.string( decoded.stdErr ) ||
                         !reader.boolean( decoded.aborting ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::BenchmarkPreparing:
                case MessageType::BenchmarkFailed:
                case MessageType::FatalErrorEncountered:
                    if ( !reader.string( decoded.text ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::BenchmarkStarting:
                    if ( !parallelReadBenchmarkInfo( reader,
                                                     decoded.benchmarkInfo ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                case MessageType::BenchmarkEnded: {
                    if ( !parallelReadBenchmarkInfo(
                             reader, decoded.benchmarkStats.info ) ) {
                        error = reader.error();
                        return false;
                    }
                    std::uint32_t sampleCount = 0;
                    if ( !reader.u32( sampleCount ) ) {
                        error = reader.error();
                        return false;
                    }
                    std::size_t const consumed =
                        parallelBenchmarkInfoEncodedSize(
                            decoded.benchmarkStats.info ) +
                        4;
                    std::size_t const remaining =
                        parallelRemainingBytes( msg.payload.size(), consumed );
                    if ( static_cast<std::uint64_t>( sampleCount ) *
                             kParallelSampleMinSize >
                         remaining ) {
                        error = "benchmark sample count exceeds payload";
                        return false;
                    }
                    decoded.benchmarkStats.samplesNs.reserve(
                        parallelReserveCount( sampleCount ) );
                    for ( std::uint32_t i = 0; i < sampleCount; ++i ) {
                        double sample = 0;
                        if ( !reader.f64AllowNonFinite( sample ) ) {
                            error = reader.error();
                            return false;
                        }
                        decoded.benchmarkStats.samplesNs.push_back( sample );
                    }
                    RecordedEstimate& mean = decoded.benchmarkStats.mean;
                    RecordedEstimate& stddev =
                        decoded.benchmarkStats.standardDeviation;
                    if ( !reader.f64AllowNonFinite( mean.point ) ||
                         !reader.f64AllowNonFinite( mean.lowerBound ) ||
                         !reader.f64AllowNonFinite( mean.upperBound ) ||
                         !reader.f64AllowNonFinite( mean.confidenceInterval ) ||
                         !reader.f64AllowNonFinite( stddev.point ) ||
                         !reader.f64AllowNonFinite( stddev.lowerBound ) ||
                         !reader.f64AllowNonFinite( stddev.upperBound ) ||
                         !reader.f64AllowNonFinite(
                             stddev.confidenceInterval ) ) {
                        error = reader.error();
                        return false;
                    }
                    for ( std::int32_t& outlier :
                          decoded.benchmarkStats.outliers ) {
                        if ( !reader.i32( outlier ) ) {
                            error = reader.error();
                            return false;
                        }
                    }
                    if ( !reader.f64AllowNonFinite(
                             decoded.benchmarkStats.outlierVariance ) ) {
                        error = reader.error();
                        return false;
                    }
                    break;
                }
                default:
                    error = "message is not an event type";
                    return false;
                }

                if ( !parallelFinishReader( reader, error ) ) { return false; }
                out = CATCH_MOVE( decoded );
                return true;
            }

            std::string encode( HelloMessage const& hello ) {
                PayloadWriter writer;
                writer.u64( hello.pid );
                writer.u64( hello.registryFingerprint );
                writer.u64( hello.testCount );
                return writer.release();
            }

            bool
            decode( StringRef payload, HelloMessage& out, std::string& error ) {
                if ( !parallelCheckPayloadSize( payload, error ) ) {
                    return false;
                }
                PayloadReader reader( payload );
                HelloMessage decoded;
                if ( !reader.u64( decoded.pid ) ||
                     !reader.u64( decoded.registryFingerprint ) ||
                     !reader.u64( decoded.testCount ) ) {
                    error = reader.error();
                    return false;
                }
                if ( !parallelFinishReader( reader, error ) ) { return false; }
                out = decoded;
                return true;
            }

            std::string encode( WelcomeMessage const& welcome ) {
                PayloadWriter writer;
                writer.u32( welcome.rngSeed );
                writer.boolean( welcome.noThrow );
                writer.boolean( welcome.showSuccessfulTests );
                writer.boolean( welcome.shouldDebugBreak );
                writer.boolean( welcome.showInvisibles );
                writer.u32( welcome.warnings );
                writer.boolean( welcome.skipBenchmarks );
                writer.boolean( welcome.benchmarkNoAnalysis );
                writer.u32( welcome.benchmarkSamples );
                writer.u32( welcome.benchmarkResamples );
                writer.f64( welcome.benchmarkConfidenceInterval );
                writer.i64( welcome.benchmarkWarmupTime );
                CATCH_ENFORCE( welcome.pathFilters.size() <=
                                   std::numeric_limits<std::uint32_t>::max(),
                               "path filter count does not fit u32" );
                writer.u32(
                    static_cast<std::uint32_t>( welcome.pathFilters.size() ) );
                for ( PathFilter const& filter : welcome.pathFilters ) {
                    writer.u8( static_cast<std::uint8_t>( filter.type ) );
                    writer.string( StringRef( filter.filter ) );
                }
                writer.boolean( welcome.useNewPathFilteringBehaviour );
                writer.boolean( welcome.prefs.shouldRedirectStdOut );
                writer.boolean( welcome.prefs.shouldReportAllAssertions );
                writer.boolean( welcome.prefs.shouldReportAllAssertionStarts );
                return writer.release();
            }

            bool decode( StringRef payload,
                         WelcomeMessage& out,
                         std::string& error ) {
                if ( !parallelCheckPayloadSize( payload, error ) ) {
                    return false;
                }
                PayloadReader reader( payload );
                WelcomeMessage decoded;
                if ( !reader.u32( decoded.rngSeed ) ||
                     !reader.boolean( decoded.noThrow ) ||
                     !reader.boolean( decoded.showSuccessfulTests ) ||
                     !reader.boolean( decoded.shouldDebugBreak ) ||
                     !reader.boolean( decoded.showInvisibles ) ||
                     !reader.u32( decoded.warnings ) ||
                     !reader.boolean( decoded.skipBenchmarks ) ||
                     !reader.boolean( decoded.benchmarkNoAnalysis ) ||
                     !reader.u32( decoded.benchmarkSamples ) ||
                     !reader.u32( decoded.benchmarkResamples ) ||
                     !reader.f64( decoded.benchmarkConfidenceInterval ) ||
                     !reader.i64( decoded.benchmarkWarmupTime ) ) {
                    error = reader.error();
                    return false;
                }
                std::uint32_t filterCount = 0;
                if ( !reader.u32( filterCount ) ) {
                    error = reader.error();
                    return false;
                }
                std::size_t const remaining = parallelRemainingBytes(
                    payload.size(), kParallelWelcomeFixedSize + 4 );
                if ( static_cast<std::uint64_t>( filterCount ) *
                         kParallelPathFilterMinSize >
                     remaining ) {
                    error = "path filter count exceeds payload";
                    return false;
                }
                decoded.pathFilters.reserve(
                    parallelReserveCount( filterCount ) );
                for ( std::uint32_t i = 0; i < filterCount; ++i ) {
                    std::uint8_t rawType = 0;
                    std::string filter;
                    if ( !reader.u8( rawType ) || !reader.string( filter ) ) {
                        error = reader.error();
                        return false;
                    }
                    PathFilter::For type = PathFilter::For::Section;
                    if ( rawType == 0 ) {
                        type = PathFilter::For::Section;
                    } else if ( rawType == 1 ) {
                        type = PathFilter::For::Generator;
                    } else {
                        error = "invalid PathFilter::For value";
                        return false;
                    }
                    decoded.pathFilters.emplace_back( type,
                                                      CATCH_MOVE( filter ) );
                }
                if ( !reader.boolean( decoded.useNewPathFilteringBehaviour ) ||
                     !reader.boolean( decoded.prefs.shouldRedirectStdOut ) ||
                     !reader.boolean(
                         decoded.prefs.shouldReportAllAssertions ) ||
                     !reader.boolean(
                         decoded.prefs.shouldReportAllAssertionStarts ) ) {
                    error = reader.error();
                    return false;
                }
                if ( !parallelFinishReader( reader, error ) ) { return false; }
                out = CATCH_MOVE( decoded );
                return true;
            }

            std::string encode( RunMessage const& run ) {
                PayloadWriter writer;
                writer.u64( run.registryIndex );
                writer.string( StringRef( run.testName ) );
                return writer.release();
            }

            bool
            decode( StringRef payload, RunMessage& out, std::string& error ) {
                if ( !parallelCheckPayloadSize( payload, error ) ) {
                    return false;
                }
                PayloadReader reader( payload );
                RunMessage decoded;
                if ( !reader.u64( decoded.registryIndex ) ||
                     !reader.string( decoded.testName ) ) {
                    error = reader.error();
                    return false;
                }
                if ( !parallelFinishReader( reader, error ) ) { return false; }
                out = CATCH_MOVE( decoded );
                return true;
            }

            std::string encode( TestEndMessage const& testEnd ) {
                PayloadWriter writer;
                writer.u64( testEnd.registryIndex );
                writer.totals( testEnd.runTotals );
                return writer.release();
            }

            bool decode( StringRef payload,
                         TestEndMessage& out,
                         std::string& error ) {
                if ( !parallelCheckPayloadSize( payload, error ) ) {
                    return false;
                }
                PayloadReader reader( payload );
                TestEndMessage decoded;
                if ( !reader.u64( decoded.registryIndex ) ||
                     !reader.totals( decoded.runTotals ) ) {
                    error = reader.error();
                    return false;
                }
                if ( !parallelFinishReader( reader, error ) ) { return false; }
                out = decoded;
                return true;
            }

            std::string encode( WorkerErrorMessage const& workerError ) {
                PayloadWriter writer;
                writer.string( StringRef( workerError.text ) );
                return writer.release();
            }

            bool decode( StringRef payload,
                         WorkerErrorMessage& out,
                         std::string& error ) {
                if ( !parallelCheckPayloadSize( payload, error ) ) {
                    return false;
                }
                PayloadReader reader( payload );
                WorkerErrorMessage decoded;
                if ( !reader.string( decoded.text ) ) {
                    error = reader.error();
                    return false;
                }
                if ( !parallelFinishReader( reader, error ) ) { return false; }
                out = CATCH_MOVE( decoded );
                return true;
            }

            WelcomeMessage makeWelcome( Config const& config,
                                        ReporterPreferences const& prefs ) {
                WelcomeMessage welcome;
                welcome.rngSeed = config.rngSeed();
                welcome.noThrow = !config.allowThrows();
                welcome.showSuccessfulTests = config.includeSuccessfulResults();
                welcome.shouldDebugBreak = config.shouldDebugBreak();
                welcome.showInvisibles = config.showInvisibles();
                if ( config.warnAboutMissingAssertions() ) {
                    welcome.warnings |=
                        static_cast<std::uint32_t>( WarnAbout::NoAssertions );
                }
                if ( config.warnAboutUnmatchedTestSpecs() ) {
                    welcome.warnings |= static_cast<std::uint32_t>(
                        WarnAbout::UnmatchedTestSpec );
                }
                if ( config.warnAboutInfiniteGenerators() ) {
                    welcome.warnings |= static_cast<std::uint32_t>(
                        WarnAbout::InfiniteGenerator );
                }
                welcome.skipBenchmarks = config.skipBenchmarks();
                welcome.benchmarkNoAnalysis = config.benchmarkNoAnalysis();
                welcome.benchmarkSamples = config.benchmarkSamples();
                welcome.benchmarkResamples = config.benchmarkResamples();
                welcome.benchmarkConfidenceInterval =
                    config.benchmarkConfidenceInterval();
                welcome.benchmarkWarmupTime = static_cast<std::int64_t>(
                    config.benchmarkWarmupTime().count() );
                welcome.pathFilters = config.getPathFilters();
                welcome.useNewPathFilteringBehaviour =
                    config.useNewFilterBehaviour();
                welcome.prefs = prefs;
                return welcome;
            }

            void applyWelcome( WelcomeMessage const& welcome,
                               ConfigData& data ) {
                data.rngSeed = welcome.rngSeed;
                data.noThrow = welcome.noThrow;
                data.showSuccessfulTests = welcome.showSuccessfulTests;
                data.shouldDebugBreak = welcome.shouldDebugBreak;
                data.showInvisibles = welcome.showInvisibles;
                data.warnings =
                    static_cast<WarnAbout::What>( welcome.warnings );
                data.skipBenchmarks = welcome.skipBenchmarks;
                data.benchmarkNoAnalysis = welcome.benchmarkNoAnalysis;
                data.benchmarkSamples = welcome.benchmarkSamples;
                data.benchmarkResamples = welcome.benchmarkResamples;
                data.benchmarkConfidenceInterval =
                    welcome.benchmarkConfidenceInterval;
                data.benchmarkWarmupTime = welcome.benchmarkWarmupTime;
                data.pathFilters = welcome.pathFilters;
                data.useNewPathFilteringBehaviour =
                    welcome.useNewPathFilteringBehaviour;
                data.abortAfter = -1;
            }

            std::uint64_t registryFingerprint(
                std::vector<TestCaseHandle> const& registrationOrder ) {
                std::uint64_t hash = kParallelFnvOffset;
                for ( TestCaseHandle const& handle : registrationOrder ) {
                    TestCaseInfo const& info = handle.getTestCaseInfo();
                    parallelHashString( hash, StringRef( info.name ) );
                    parallelHashString( hash, info.className );
                    parallelHashString( hash, StringRef( info.lineInfo.file ) );
                    std::string const line =
                        std::to_string( info.lineInfo.line );
                    parallelHashBytes( hash, line.data(), line.size() );
                    char const newline = '\n';
                    parallelHashBytes( hash, &newline, 1 );
                }
                return hash;
            }

            bool toRegistryIndices(
                std::vector<TestCaseHandle const*> const& runList,
                std::vector<TestCaseHandle> const& registrationOrder,
                std::vector<std::uint64_t>& out,
                std::string& error ) {
                std::unordered_map<TestCaseInfo const*, std::uint64_t>
                    indexByIdentity;
                indexByIdentity.reserve( registrationOrder.size() );
                for ( std::size_t i = 0; i < registrationOrder.size(); ++i ) {
                    indexByIdentity.emplace(
                        &registrationOrder[i].getTestCaseInfo(),
                        static_cast<std::uint64_t>( i ) );
                }
                out.clear();
                out.reserve( runList.size() );
                for ( TestCaseHandle const* handle : runList ) {
                    if ( handle == nullptr ) {
                        error = "test case '' is not in the test registry";
                        return false;
                    }
                    auto const it =
                        indexByIdentity.find( &handle->getTestCaseInfo() );
                    if ( it == indexByIdentity.end() ) {
                        error = "test case '" + handle->getTestCaseInfo().name +
                                "' is not in the test registry";
                        return false;
                    }
                    out.push_back( it->second );
                }
                return true;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
