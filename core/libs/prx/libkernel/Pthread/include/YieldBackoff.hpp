#ifndef PRX_LIBKERNEL_PTHREAD_INCLUDE_YIELDBACKOFF_HPP
#define PRX_LIBKERNEL_PTHREAD_INCLUDE_YIELDBACKOFF_HPP

#include <cstdint>

class YieldBackoff {
public:
    static constexpr std::uint64_t ApartNanos = 20000;
    static constexpr std::uint32_t Patience = 512;

    bool Rests(std::uint64_t now) {
        if (now - _ended > ApartNanos) _yields = 0;
        else if (_yields < Patience) ++_yields;
        return _yields >= Patience;
    }

    void Ended(std::uint64_t now) {
        _ended = now;
    }

private:
    std::uint64_t _ended = 0;
    std::uint32_t _yields = 0;
};

#endif
