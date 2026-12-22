#ifndef CORE_RECOMPILER_INCLUDE_RX_ARITHMETIC_HPP
#define CORE_RECOMPILER_INCLUDE_RX_ARITHMETIC_HPP

#include "rx/Runtime.hpp"

#include "rx/Std.hpp"

namespace rx {

struct Flags {
    bool cf = false;
    bool pf = false;
    bool af = false;
    bool zf = false;
    bool sf = false;
    bool of = false;
};

template <typename T>
inline constexpr unsigned Bits = sizeof(T) * 8;

template <typename T>
[[gnu::always_inline]] inline bool Msb(T value) {
    return (value >> (Bits<T> - 1)) != 0;
}

template <typename T>
[[gnu::always_inline]] inline void ResultFlags(Flags& flags, T result) {
    flags.zf = result == 0;
    flags.sf = Msb(result);
    flags.pf = EvenParity(result);
}

#if defined(RX_COMPACT_ARITHMETIC)
#define RX_ARITHMETIC_ATTRIBUTE [[gnu::noinline, gnu::visibility("hidden")]]
#else
#define RX_ARITHMETIC_ATTRIBUTE [[gnu::always_inline]]
#endif

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Add(Flags& flags, T left, T right) {
    const T result = static_cast<T>(left + right);
    flags.cf = result < left;
    flags.of = Msb(static_cast<T>((left ^ result) & (right ^ result)));
    flags.af = ((left ^ right ^ result) & 0x10) != 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Adc(Flags& flags, T left, T right) {
    const bool carry = flags.cf;
    const T partial = static_cast<T>(left + right);
    const T result = static_cast<T>(partial + (carry ? 1 : 0));
    flags.cf = partial < left || (carry && result < partial);
    flags.of = Msb(static_cast<T>((left ^ result) & (right ^ result)));
    flags.af = ((left ^ right ^ result) & 0x10) != 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Sub(Flags& flags, T left, T right) {
    const T result = static_cast<T>(left - right);
    flags.cf = left < right;
    flags.of = Msb(static_cast<T>((left ^ right) & (left ^ result)));
    flags.af = ((left ^ right ^ result) & 0x10) != 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Sbb(Flags& flags, T left, T right) {
    const bool borrow = flags.cf;
    const T result = static_cast<T>(left - right - (borrow ? 1 : 0));
    flags.cf = borrow ? left <= right : left < right;
    flags.of = Msb(static_cast<T>((left ^ right) & (left ^ result)));
    flags.af = ((left ^ right ^ result) & 0x10) != 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Logic(Flags& flags, T result) {
    flags.cf = false;
    flags.of = false;
    flags.af = false;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Inc(Flags& flags, T value) {
    const T result = static_cast<T>(value + 1);
    flags.of = result == (T{1} << (Bits<T> - 1));
    flags.af = (result & 0xF) == 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Dec(Flags& flags, T value) {
    const T result = static_cast<T>(value - 1);
    flags.of = value == (T{1} << (Bits<T> - 1));
    flags.af = (value & 0xF) == 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Neg(Flags& flags, T value) {
    const T result = static_cast<T>(T{0} - value);
    flags.cf = value != 0;
    flags.of = value == (T{1} << (Bits<T> - 1));
    flags.af = (value & 0xF) != 0;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline unsigned ShiftCount(std::uint8_t count) {
    return count & (Bits<T> == 64 ? 63u : 31u);
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Shl(Flags& flags, T value, std::uint8_t rawCount) {
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    const T result = count >= Bits<T> ? T{0} : static_cast<T>(value << count);
    flags.cf = count <= Bits<T> ? ((value >> (Bits<T> - count)) & 1) != 0 : false;
    flags.of = Msb(result) != flags.cf;
    flags.af = false;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T ShiftLeftDouble(Flags& flags, T value, T fill, std::uint8_t rawCount) {
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    using Wide = std::conditional_t<(sizeof(T) < 8), std::uint64_t, unsigned __int128>;
    const Wide combined = (static_cast<Wide>(value) << Bits<T>) | fill;
    const T result = static_cast<T>((combined << count) >> Bits<T>);
    flags.cf = ((combined >> (2 * Bits<T> - count)) & 1) != 0;
    flags.of = Msb(result) != Msb(value);
    flags.af = false;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T ShiftRightDouble(Flags& flags, T value, T fill, std::uint8_t rawCount) {
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    using Wide = std::conditional_t<(sizeof(T) < 8), std::uint64_t, unsigned __int128>;
    const Wide combined = (static_cast<Wide>(fill) << Bits<T>) | value;
    const T result = static_cast<T>(combined >> count);
    flags.cf = ((combined >> (count - 1)) & 1) != 0;
    flags.of = Msb(result) != Msb(value);
    flags.af = false;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Shr(Flags& flags, T value, std::uint8_t rawCount) {
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    const T result = count >= Bits<T> ? T{0} : static_cast<T>(value >> count);
    flags.cf = count <= Bits<T> ? ((value >> (count - 1)) & 1) != 0 : false;
    flags.of = Msb(value);
    flags.af = false;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Sar(Flags& flags, T value, std::uint8_t rawCount) {
    using Signed = std::make_signed_t<T>;
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    const unsigned effective = count >= Bits<T> ? Bits<T> - 1 : count;
    const T result = static_cast<T>(static_cast<Signed>(value) >> effective);
    flags.cf = ((static_cast<Signed>(value) >> (count >= Bits<T> ? Bits<T> - 1 : count - 1)) & 1) != 0;
    flags.of = false;
    flags.af = false;
    ResultFlags(flags, result);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Rol(Flags& flags, T value, std::uint8_t rawCount) {
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    const unsigned rotate = count % Bits<T>;
    const T result = rotate == 0 ? value : static_cast<T>((value << rotate) | (value >> (Bits<T> - rotate)));
    flags.cf = (result & 1) != 0;
    flags.of = Msb(result) != flags.cf;
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Ror(Flags& flags, T value, std::uint8_t rawCount) {
    const unsigned count = ShiftCount<T>(rawCount);
    if (count == 0) return value;
    const unsigned rotate = count % Bits<T>;
    const T result = rotate == 0 ? value : static_cast<T>((value >> rotate) | (value << (Bits<T> - rotate)));
    flags.cf = Msb(result);
    flags.of = Msb(result) != (((result >> (Bits<T> - 2)) & 1) != 0);
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T ImulTruncate(Flags& flags, T left, T right) {
    using Signed = std::make_signed_t<T>;
    if constexpr (Bits<T> == 64) {
        const __int128 full = static_cast<__int128>(static_cast<Signed>(left)) * static_cast<Signed>(right);
        const T result = static_cast<T>(full);
        flags.cf = flags.of = full != static_cast<__int128>(static_cast<Signed>(result));
        ResultFlags(flags, result);
        return result;
    } else {
        const std::int64_t full = static_cast<std::int64_t>(static_cast<Signed>(left)) * static_cast<Signed>(right);
        const T result = static_cast<T>(full);
        flags.cf = flags.of = full != static_cast<std::int64_t>(static_cast<Signed>(result));
        ResultFlags(flags, result);
        return result;
    }
}

template <typename T>
struct WideResult {
    T low;
    T high;
};

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline WideResult<T> Mul(Flags& flags, T left, T right) {
    if constexpr (Bits<T> == 64) {
        const unsigned __int128 full = static_cast<unsigned __int128>(left) * right;
        const WideResult<T> result{static_cast<T>(full), static_cast<T>(full >> 64)};
        flags.cf = flags.of = result.high != 0;
        ResultFlags(flags, result.low);
        return result;
    } else {
        const std::uint64_t full = static_cast<std::uint64_t>(left) * right;
        const WideResult<T> result{static_cast<T>(full), static_cast<T>(full >> Bits<T>)};
        flags.cf = flags.of = result.high != 0;
        ResultFlags(flags, result.low);
        return result;
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline WideResult<T> Imul(Flags& flags, T left, T right) {
    using Signed = std::make_signed_t<T>;
    if constexpr (Bits<T> == 64) {
        const __int128 full = static_cast<__int128>(static_cast<Signed>(left)) * static_cast<Signed>(right);
        const WideResult<T> result{static_cast<T>(full), static_cast<T>(static_cast<unsigned __int128>(full) >> 64)};
        flags.cf = flags.of = full != static_cast<__int128>(static_cast<Signed>(result.low));
        ResultFlags(flags, result.low);
        return result;
    } else {
        const std::int64_t full = static_cast<std::int64_t>(static_cast<Signed>(left)) * static_cast<Signed>(right);
        const WideResult<T> result{static_cast<T>(full), static_cast<T>(static_cast<std::uint64_t>(full) >> Bits<T>)};
        flags.cf = flags.of = full != static_cast<std::int64_t>(static_cast<Signed>(result.low));
        ResultFlags(flags, result.low);
        return result;
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline WideResult<T> Div(GuestContext* context, std::uint64_t address, T high, T low, T divisor) {
    if (divisor == 0) DivideError(context, address);
    if constexpr (Bits<T> == 64) {
        const unsigned __int128 dividend = (static_cast<unsigned __int128>(high) << 64) | low;
        const unsigned __int128 quotient = dividend / divisor;
        if ((quotient >> 64) != 0) DivideError(context, address);
        return {static_cast<T>(quotient), static_cast<T>(dividend % divisor)};
    } else {
        const std::uint64_t dividend = (static_cast<std::uint64_t>(high) << Bits<T>) | low;
        const std::uint64_t quotient = dividend / divisor;
        if ((quotient >> Bits<T>) != 0) DivideError(context, address);
        return {static_cast<T>(quotient), static_cast<T>(dividend % divisor)};
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline WideResult<T> Idiv(GuestContext* context, std::uint64_t address, T high, T low, T divisor) {
    using Signed = std::make_signed_t<T>;
    if (divisor == 0) DivideError(context, address);
    if constexpr (Bits<T> == 64) {
        const __int128 dividend = static_cast<__int128>((static_cast<unsigned __int128>(high) << 64) | low);
        const __int128 signedDivisor = static_cast<Signed>(divisor);
        if (dividend == (static_cast<__int128>(1) << 127) && signedDivisor == -1) DivideError(context, address);
        const __int128 quotient = dividend / signedDivisor;
        if (quotient > std::numeric_limits<Signed>::max() || quotient < std::numeric_limits<Signed>::min()) DivideError(context, address);
        return {static_cast<T>(quotient), static_cast<T>(dividend % signedDivisor)};
    } else {
        const std::int64_t dividend = static_cast<std::int64_t>((static_cast<std::uint64_t>(high) << Bits<T>) | low);
        const std::int64_t signedDivisor = static_cast<Signed>(divisor);
        if (Bits<T> == 32 && dividend == std::numeric_limits<std::int64_t>::min() && signedDivisor == -1) DivideError(context, address);
        const std::int64_t quotient = dividend / signedDivisor;
        if (quotient > std::numeric_limits<Signed>::max() || quotient < std::numeric_limits<Signed>::min()) DivideError(context, address);
        return {static_cast<T>(quotient), static_cast<T>(dividend % signedDivisor)};
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T BitExtract(T source, unsigned start, unsigned length) {
    constexpr unsigned bits = sizeof(T) * 8;
    if (start >= bits) return 0;
    const T shifted = static_cast<T>(source >> start);
    if (length >= bits) return shifted;
    return static_cast<T>(shifted & ((T{1} << length) - 1));
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T ZeroHighBits(T source, unsigned index) {
    constexpr unsigned bits = sizeof(T) * 8;
    if (index >= bits) return source;
    return static_cast<T>(source & ((T{1} << index) - 1));
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Deposit(T source, T mask) {
    T result = 0;
    for (T bit = 1; mask != 0; bit = static_cast<T>(bit << 1)) {
        const T lowest = static_cast<T>(mask & (0 - mask));
        if (source & bit) result = static_cast<T>(result | lowest);
        mask = static_cast<T>(mask & (mask - 1));
    }
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T Extract(T source, T mask) {
    T result = 0;
    for (T bit = 1; mask != 0; bit = static_cast<T>(bit << 1)) {
        const T lowest = static_cast<T>(mask & (0 - mask));
        if (source & lowest) result = static_cast<T>(result | bit);
        mask = static_cast<T>(mask & (mask - 1));
    }
    return result;
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline T RotateRight(T value, unsigned count) {
    constexpr unsigned bits = sizeof(T) * 8;
    count &= bits - 1;
    if (count == 0) return value;
    return static_cast<T>((value >> count) | (value << (bits - count)));
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline void RepeatMove(std::uint64_t& destination, std::uint64_t& source, std::uint64_t& count) {
    const std::uint64_t bytes = count * sizeof(T);
    if (count != 0 && (destination <= source || destination >= source + bytes)) {
        std::memmove(reinterpret_cast<void*>(destination), reinterpret_cast<const void*>(source), bytes);
        destination += bytes;
        source += bytes;
        count = 0;
        return;
    }
    while (count != 0) {
        Store<T>(destination, Load<T>(source));
        destination += sizeof(T);
        source += sizeof(T);
        --count;
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline void RepeatStore(std::uint64_t& destination, std::uint64_t& count, T value) {
    if constexpr (sizeof(T) == 1) {
        std::memset(reinterpret_cast<void*>(destination), value, count);
        destination += count;
        count = 0;
    } else {
        while (count != 0) {
            Store<T>(destination, value);
            destination += sizeof(T);
            --count;
        }
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline void RepeatCompare(Flags& flags, std::uint64_t& destination, std::uint64_t& source, std::uint64_t& count, bool whileEqual) {
    while (count != 0) {
        Sub<T>(flags, Load<T>(source), Load<T>(destination));
        destination += sizeof(T);
        source += sizeof(T);
        --count;
        if (flags.zf != whileEqual) break;
    }
}

template <typename T>
RX_ARITHMETIC_ATTRIBUTE inline void RepeatScan(Flags& flags, std::uint64_t& destination, std::uint64_t& count, T value, bool whileEqual) {
    while (count != 0) {
        Sub<T>(flags, value, Load<T>(destination));
        destination += sizeof(T);
        --count;
        if (flags.zf != whileEqual) break;
    }
}

}

#undef RX_ARITHMETIC_ATTRIBUTE

#endif
