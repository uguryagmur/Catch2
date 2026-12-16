
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/benchmark/catch_clock.hpp>
#include <catch2/benchmark/catch_estimate.hpp>
#include <catch2/benchmark/catch_outlier_classification.hpp>
#include <catch2/benchmark/detail/catch_benchmark_stats.hpp>
#include <catch2/catch_assertion_result.hpp>
#include <catch2/catch_section_info.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {

                std::string refToString( StringRef ref ) {
                    return std::string( ref.data(), ref.size() );
                }

                std::string quote( std::string const& value ) {
                    std::string out;
                    out.reserve( value.size() + 2 );
                    out.push_back( '"' );
                    for ( char c : value ) {
                        switch ( c ) {
                        case '\\':
                            out += "\\\\";
                            break;
                        case '"':
                            out += "\\\"";
                            break;
                        case '\n':
                            out += "\\n";
                            break;
                        case '\r':
                            out += "\\r";
                            break;
                        case '\t':
                            out += "\\t";
                            break;
                        default:
                            out.push_back( c );
                            break;
                        }
                    }
                    out.push_back( '"' );
                    return out;
                }

                std::string number( double value ) {
                    std::ostringstream out;
                    out.precision( 17 );
                    out << value;
                    return out.str();
                }

                char const* boolean( bool value ) { return value ? "1" : "0"; }

                void appendRawCounts( std::ostringstream& out,
                                      char const* prefix,
                                      Counts const& counts ) {
                    out << ' ' << prefix << "_passed=" << counts.passed << ' '
                        << prefix << "_failed=" << counts.failed << ' '
                        << prefix << "_failed_but_ok=" << counts.failedButOk
                        << ' ' << prefix << "_skipped=" << counts.skipped;
                }

                void appendTotals( std::ostringstream& out,
                                   Totals const& totals ) {
                    appendRawCounts( out, "assertions", totals.assertions );
                    appendRawCounts( out, "test_cases", totals.testCases );
                }

                void appendLineInfo( std::ostringstream& out,
                                     char const* prefix,
                                     SourceLineInfo const& lineInfo ) {
                    out << ' ' << prefix << "_file=" << quote( lineInfo.file )
                        << ' ' << prefix << "_line=" << lineInfo.line;
                }

                void appendTestCaseInfo( std::ostringstream& out,
                                         TestCaseInfo const& info ) {
                    out << " name=" << quote( info.name )
                        << " class=" << quote( refToString( info.className ) )
                        << " tags=" << quote( info.tagsAsString() );
                    appendLineInfo( out, "test", info.lineInfo );
                    out << " properties=" << static_cast<int>( info.properties )
                        << " hidden=" << boolean( info.isHidden() )
                        << " throws=" << boolean( info.throws() )
                        << " ok_to_fail=" << boolean( info.okToFail() )
                        << " expected_to_fail="
                        << boolean( info.expectedToFail() );
                }

                void appendSectionInfo( std::ostringstream& out,
                                        SectionInfo const& info ) {
                    out << " name=" << quote( info.name );
                    appendLineInfo( out, "section", info.lineInfo );
                }

                void appendAssertionInfo( std::ostringstream& out,
                                          AssertionInfo const& info ) {
                    out << " macro=" << quote( refToString( info.macroName ) )
                        << " expr="
                        << quote( refToString( info.capturedExpression ) );
                    appendLineInfo( out, "assertion", info.lineInfo );
                    out << " disposition="
                        << static_cast<int>( info.resultDisposition );
                }

                void appendMessageInfo( std::ostringstream& out,
                                        std::size_t index,
                                        MessageInfo const& info ) {
                    std::string prefix = "info." + std::to_string( index );
                    out << ' ' << prefix
                        << ".macro=" << quote( refToString( info.macroName ) )
                        << ' ' << prefix
                        << ".message=" << quote( info.message );
                    appendLineInfo( out, prefix.c_str(), info.lineInfo );
                    out << ' ' << prefix
                        << ".type=" << static_cast<int>( info.type ) << ' '
                        << prefix << ".sequence=" << info.sequence;
                }

                void appendBenchmarkInfo( std::ostringstream& out,
                                          BenchmarkInfo const& info ) {
                    out << " benchmark_name=" << quote( info.name )
                        << " estimated_duration="
                        << number( info.estimatedDuration )
                        << " iterations=" << info.iterations
                        << " samples=" << info.samples
                        << " resamples=" << info.resamples
                        << " clock_resolution="
                        << number( info.clockResolution )
                        << " clock_cost=" << number( info.clockCost );
                }

                void
                appendEstimate( std::ostringstream& out,
                                char const* prefix,
                                Benchmark::Estimate<Benchmark::FDuration> const&
                                    estimate ) {
                    out << ' ' << prefix
                        << ".point=" << number( estimate.point.count() ) << ' '
                        << prefix << ".lower_bound="
                        << number( estimate.lower_bound.count() ) << ' '
                        << prefix << ".upper_bound="
                        << number( estimate.upper_bound.count() ) << ' '
                        << prefix << ".confidence_interval="
                        << number( estimate.confidence_interval );
                }

                void appendBenchmarkStats( std::ostringstream& out,
                                           BenchmarkStats<> const& stats ) {
                    appendBenchmarkInfo( out, stats.info );
                    out << " sample_count=" << stats.samples.size();
                    for ( std::size_t i = 0; i < stats.samples.size(); ++i ) {
                        out << " sample." << i << '='
                            << number( stats.samples[i].count() );
                    }
                    appendEstimate( out, "mean", stats.mean );
                    appendEstimate(
                        out, "standard_deviation", stats.standardDeviation );
                    out << " outliers_samples_seen="
                        << stats.outliers.samples_seen
                        << " outliers_low_severe=" << stats.outliers.low_severe
                        << " outliers_low_mild=" << stats.outliers.low_mild
                        << " outliers_high_mild=" << stats.outliers.high_mild
                        << " outliers_high_severe="
                        << stats.outliers.high_severe << " outlier_variance="
                        << number( stats.outlierVariance );
                }

                void appendTestCaseStats( std::ostringstream& out,
                                          TestCaseStats const& stats ) {
                    appendTestCaseInfo( out, *stats.testInfo );
                    appendTotals( out, stats.totals );
                    out << " stdout=" << quote( stats.stdOut )
                        << " stderr=" << quote( stats.stdErr )
                        << " aborting=" << boolean( stats.aborting );
                }

            } // namespace

            class ParallelEventDumpListener final : public EventListenerBase {
            public:
                explicit ParallelEventDumpListener( IConfig const* config ):
                    EventListenerBase( config ) {
                    m_preferences.shouldReportAllAssertions = true;
                    m_preferences.shouldReportAllAssertionStarts = true;
                    char const* path =
                        std::getenv( "CATCH_PARALLEL_EVENT_DUMP" );
                    if ( path != nullptr && path[0] != '\0' ) { m_path = path; }
                }

                ~ParallelEventDumpListener() override;

                static std::string getDescription() {
                    return "Dumps Catch2 events for parallel differential "
                           "tests";
                }

                void noMatchingTestCases( StringRef spec ) override {
                    std::ostringstream out;
                    out << "event=noMatchingTestCases spec="
                        << quote( refToString( spec ) );
                    emit( out.str() );
                }

                void reportInvalidTestSpec( StringRef spec ) override {
                    std::ostringstream out;
                    out << "event=reportInvalidTestSpec spec="
                        << quote( refToString( spec ) );
                    emit( out.str() );
                }

                void testRunStarting( TestRunInfo const& info ) override {
                    std::ostringstream out;
                    out << "event=testRunStarting run_name="
                        << quote( refToString( info.name ) );
                    emit( out.str() );
                }

                void testCaseStarting( TestCaseInfo const& info ) override {
                    std::ostringstream out;
                    out << "event=testCaseStarting";
                    appendTestCaseInfo( out, info );
                    emit( out.str() );
                }

                void
                testCasePartialStarting( TestCaseInfo const& info,
                                         std::uint64_t partNumber ) override {
                    std::ostringstream out;
                    out << "event=testCasePartialStarting part=" << partNumber;
                    appendTestCaseInfo( out, info );
                    emit( out.str() );
                }

                void sectionStarting( SectionInfo const& info ) override {
                    std::ostringstream out;
                    out << "event=sectionStarting";
                    appendSectionInfo( out, info );
                    emit( out.str() );
                }

                void benchmarkPreparing( StringRef name ) override {
                    std::ostringstream out;
                    out << "event=benchmarkPreparing name="
                        << quote( refToString( name ) );
                    emit( out.str() );
                }

                void benchmarkStarting( BenchmarkInfo const& info ) override {
                    std::ostringstream out;
                    out << "event=benchmarkStarting";
                    appendBenchmarkInfo( out, info );
                    emit( out.str() );
                }

                void benchmarkEnded( BenchmarkStats<> const& stats ) override {
                    std::ostringstream out;
                    out << "event=benchmarkEnded";
                    appendBenchmarkStats( out, stats );
                    emit( out.str() );
                }

                void benchmarkFailed( StringRef error ) override {
                    std::ostringstream out;
                    out << "event=benchmarkFailed error="
                        << quote( refToString( error ) );
                    emit( out.str() );
                }

                void assertionStarting( AssertionInfo const& info ) override {
                    std::ostringstream out;
                    out << "event=assertionStarting";
                    appendAssertionInfo( out, info );
                    emit( out.str() );
                }

                void assertionEnded( AssertionStats const& stats ) override {
                    std::ostringstream out;
                    out << "event=assertionEnded";
                    AssertionResult const& result = stats.assertionResult;
                    appendAssertionInfo( out, result.m_info );
                    out << " type="
                        << static_cast<int>( result.getResultType() )
                        << " message="
                        << quote( refToString( result.getMessage() ) )
                        << " expression=" << quote( result.getExpression() )
                        << " expression_in_macro="
                        << quote( result.getExpressionInMacro() )
                        << " expanded="
                        << quote( result.getExpandedExpression() )
                        << " has_expression="
                        << boolean( result.hasExpression() )
                        << " has_message=" << boolean( result.hasMessage() )
                        << " has_expanded="
                        << boolean( result.hasExpandedExpression() )
                        << " is_ok=" << boolean( result.isOk() )
                        << " succeeded=" << boolean( result.succeeded() )
                        << " lazy_expression_present="
                        << boolean( static_cast<bool>(
                               result.m_resultData.lazyExpression ) );
                    appendTotals( out, stats.totals );
                    out << " info_count=" << stats.infoMessages.size();
                    for ( std::size_t i = 0; i < stats.infoMessages.size();
                          ++i ) {
                        appendMessageInfo( out, i, stats.infoMessages[i] );
                    }
                    emit( out.str() );
                }

                void sectionEnded( SectionStats const& stats ) override {
                    std::ostringstream out;
                    out << "event=sectionEnded";
                    appendSectionInfo( out, stats.sectionInfo );
                    appendRawCounts(
                        out, "section_assertions", stats.assertions );
                    out << " duration=" << number( stats.durationInSeconds )
                        << " missing_assertions="
                        << boolean( stats.missingAssertions );
                    emit( out.str() );
                }

                void testCasePartialEnded( TestCaseStats const& stats,
                                           std::uint64_t partNumber ) override {
                    std::ostringstream out;
                    out << "event=testCasePartialEnded part=" << partNumber;
                    appendTestCaseStats( out, stats );
                    emit( out.str() );
                }

                void testCaseEnded( TestCaseStats const& stats ) override {
                    std::ostringstream out;
                    out << "event=testCaseEnded";
                    appendTestCaseStats( out, stats );
                    emit( out.str() );
                }

                void testRunEnded( TestRunStats const& stats ) override {
                    std::ostringstream out;
                    out << "event=testRunEnded run_name="
                        << quote( refToString( stats.runInfo.name ) );
                    appendTotals( out, stats.totals );
                    out << " aborting=" << boolean( stats.aborting );
                    emit( out.str() );
                }

                void skipTest( TestCaseInfo const& info ) override {
                    std::ostringstream out;
                    out << "event=skipTest";
                    appendTestCaseInfo( out, info );
                    emit( out.str() );
                }

                void fatalErrorEncountered( StringRef error ) override {
                    std::ostringstream out;
                    out << "event=fatalErrorEncountered error="
                        << quote( refToString( error ) );
                    emit( out.str() );
                }

            private:
                std::string m_path;

                void emit( std::string const& line ) {
                    if ( m_path.empty() ) { return; }
                    std::ofstream out( m_path.c_str(),
                                       std::ios::out | std::ios::app );
                    if ( !out ) { return; }
                    out << line << '\n';
                    out.flush();
                }
            };

            ParallelEventDumpListener::~ParallelEventDumpListener() = default;

            CATCH_REGISTER_LISTENER( ParallelEventDumpListener )

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
