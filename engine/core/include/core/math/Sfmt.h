//
// Created by Zach Lee on 2021/12/4.
//

#pragma once
// SFMT.h references __m256i/__m512i whenever __AVX2__ is defined (e.g. x86-64-v3),
// but only includes <immintrin.h> when HAVE_SSE2 is also defined.
#if defined(__AVX2__) && !defined(HAVE_SSE2)
#include <immintrin.h>
#endif
#include <SFMT.h>
#include <mutex>

namespace sky {

    class SFMTRandom {
    public:
        explicit SFMTRandom(uint32_t s);
        SFMTRandom();
        ~SFMTRandom() = default;

        uint32_t GenU32();

        uint64_t GenU64();

    private:
        uint32_t           seed = 0;
        sfmt_t             sfmt;
        mutable std::mutex mutex;
    };

} // namespace sky