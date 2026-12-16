
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_context.hpp>
#include <catch2/internal/catch_random_number_generator.hpp>

namespace Catch {

    Context Context::currentContext;

#if defined( CATCH_CONFIG_PARALLEL_THREADS )
    namespace {
        thread_local Context* t_boundContext = nullptr;
    }

    Context& getCurrentMutableContext() {
        return t_boundContext ? *t_boundContext : Context::currentContext;
    }

    Context const& getCurrentContext() {
        return t_boundContext ? *t_boundContext : Context::currentContext;
    }
#else
    Context& getCurrentMutableContext() {
        return Context::currentContext;
    }
#endif

    SimplePcg32& sharedRng() {
#if defined( CATCH_CONFIG_PARALLEL_THREADS )
        static thread_local SimplePcg32 s_rng;
#else
        static SimplePcg32 s_rng;
#endif
        return s_rng;
    }

#if defined( CATCH_CONFIG_PARALLEL_THREADS )
    namespace Detail {
        ScopedThreadContext::ScopedThreadContext( IConfig const* config ):
            m_previous( t_boundContext ) {
            m_context.setConfig( config );
            m_context.setResultCapture( nullptr );
            t_boundContext = &m_context;
        }

        ScopedThreadContext::~ScopedThreadContext() {
            t_boundContext = m_previous;
        }
    } // namespace Detail
#endif

}
