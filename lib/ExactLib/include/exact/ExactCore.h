// ExactCore.h -- assembled by neo/idlib/exact/tests/assemble_exact.py from parts/C0_decls.h, C1_arith.h, C2_triple.h (plan rev R,
// WP2.1). Do not edit: edit the parts and reassemble. The engine copy is the master; sinkbroom vendors it byte for byte
// (TC8, G2). C++17, dependency-free; TUs that include it build with FP contraction off (TC2).
#ifndef EXACT_CORE_H
#define EXACT_CORE_H

// ExactCore part C0 -- declarations (WP2.0). Do not edit outside TC8's rule (a change after 2C-2 goes through the director).
//
// Source: STAGES/00-CONTRACTS.md TC8 (verbatim) with the director's amendments (STAGES/01-DIRECTOR-LOG.md: 2C-2 "TC8
// amendment" OUT_OF_RANGE; 2C-0 CR0.1 P3 as coverage; 2C-5 CR5.1 P6 closed over exposed plus cell-plane faces; 2C-S R-S.1
// general bounds, R-S.2 split face roles, R-S.3 triple range), plus 2C-2 SC2.2-SC2.4 (STAGES/2C-2/00-PLAN.md section 2).
//
// Part conventions (every 2C-2 part, C0-C4 and T0-T8):
//  - an include guard EXACT_PART_<NAME>_H, the system headers it needs, then the parts it builds on, each as a line of its
//    own `#include "<part>.h"`, then the code. WP2.1 concatenates the parts in the plan's order (rev R: ExactCore.h: C0 C1 C2;
//    ExactTerrain.h: T0 T1 T2m T4 T5 T7 XSplit T3m) and drops every line `#include "<part>.h"` that names a part
//    (tests/assemble_exact.py).
//  - TC8: C++17; includes only <cstdint>, <cstddef>, <cmath>; no STL, exceptions, RTTI, allocation, globals with
//    constructors, long double or compiler extensions (no __int128); every entry point writes caller buffers; namespace
//    exact. Every function is inline, every table constexpr (SC2.2). No identifier of the core is spelled OVERFLOW: MSVC's
//    <math.h> defines that SVID macro, so the enumerator is OUT_OF_RANGE and no part may #undef it (director's log). TC4's
//    text code word "overflow" is unchanged.
//  - TUs that include the core build with FP contraction off (-ffp-contract=off; MSVC without /fp:contract), TC2.
#ifndef EXACT_PART_C0_DECLS_H
#define EXACT_PART_C0_DECLS_H

#include <cstdint>
#include <cstddef>
#include <cmath>

namespace exact {

// ---- TC8 ---------------------------------------------------------------------------------------------------------------
constexpr uint32_t EXACT_CORE_VERSION = 1;
enum Status : uint32_t { OK = 0, DEGENERATE, OUT_OF_RANGE, CAPACITY, NONCONVEX, NONCONFORMING, BADINPUT };

// Input budget (SC2.2, stated as general predicates per R-S.1; the terrain client's tighter TC1 table is in ExactTerrain.h).
// Every entry point accepts
//   Point   |x|, |y| <= 2^17 + 2^10, |z| < 2^18                       (TC1's map frame)
//   RPoint  |x|, |y|, |z| < 2^56, 1 <= w < 2^37, canonical (TC2)
//   Plane   |a|, |b|, |c| < 2^31, |d| < 2^50, canonical (TC2)
//   Triple  every coordinate of magnitude < 2^24 (float-exact; R-S.3)
// and returns OUT_OF_RANGE outside it, never an approximation. Map-frame points whose piece edges are <= 2^13 per axis (R-S.1)
// and terrain inputs under TC1 always stay inside. Products inside the budget: Side < 2^89, coordinate compares < 2^93,
// Cramer numerators < 2^115 (each of three terms < 2^113) in I128; squared edge lengths, 4x4 homogeneous determinants and
// edge x edge separating axes <= 2^210 in detail::I256.
struct I128   { uint64_t lo; int64_t hi; };            // value = hi * 2^64 + lo (two's complement)
inline I128 Mul( int64_t a, int64_t b );               // exact
inline int  Cmp( I128 a, I128 b );                     // -1, 0, +1
struct Point  { int64_t x, y, z; };
struct RPoint { int64_t x, y, z, w; };                 // TC2 canonical form: (x/w, y/w, z/w), w >= 1, gcd(x, y, z, w) = 1
struct Plane  { int64_t a, b, c, d; };                 // TC2 key: a x + b y + c z = d, gcd(|a|, |b|, |c|) = 1,
                                                       // c > 0, or c = 0 and b > 0, or c = b = 0 and a > 0
struct Triple { Point p[3]; };                         // Valve 220 text order

// p0, p1, p2 integer; key = reduced (p1 - p0) x (p2 - p0) in canonical sign, d = key . p0; orient = +1 iff the reduced cross
// product equals the key's normal (else -1). Collinear: DEGENERATE. Outside the budget: OUT_OF_RANGE.
inline Status   PlaneFromPoints( const Point& p0, const Point& p1, const Point& p2, Plane* key, int* orient );
// TC2 canonical triple (M2.2): reduced basis (u, v) of the plane lattice with |u|^2 <= |v|^2 (ties: lexicographically smaller
// u), first non-zero component of u positive, u x v = +n, and the tie rule u . v in (-|u|^2/2, |u|^2/2] (director's log);
// P0 = Q + floor(alpha + 1/2) u + floor(beta + 1/2) v at the foot F = d n / |n|^2; orient +1 -> (P0 + u, P0, P0 + v),
// orient -1 -> (P0 + v, P0, P0 + u). Non-canonical key or orient not +-1: BADINPUT; a coordinate reaching 2^24: OUT_OF_RANGE.
inline Status   CanonicalTriple( const Plane& key, int orient, Triple* out );
inline uint32_t PlaneHash( const Plane& key );         // clients intern with their own table; Crc32( 0, LE bytes of a, b, c, d )
inline int      Side( const Plane& key, const RPoint& p );    // -1, 0, +1, exact: sign( a x + b y + c z - d w )
inline Status   Intersect3( const Plane& p, const Plane& q, const Plane& r, RPoint* out );   // DEGENERATE when det = 0
// Bit-exact idPlane::FromPoints of the triple (TC2): float cross, idVec3::Normalize with InvSqrt = sqrtf( 1.0f / x ),
// FixDegenerateNormal, d = -( n . p2 ). Floor-class predictions and tests only.
inline void     EngineFloatPlane( const Triple& t, float out[4] );
inline void     ToFloat( const RPoint& p, float out[3] );     // correctly rounded (round half to even) per coordinate
inline void     ToDouble( const RPoint& p, double out[3] );   // correctly rounded (round half to even) per coordinate
inline uint32_t Crc32( uint32_t crc, const void* data, size_t bytes );   // zlib; Crc32( 0, ... ) starts

// The general split and validation API (Face, Piece, PieceSet, SplitParams, ConformingSplit, Check, Violation,
// ValidatePieces, P1-P7, FACE_TAG_CLOSING, FACE_ROLE_SPLIT) is shelved in tests/shelf/C0s_general.h (rev R, TC8 as
// amended: the shipped header is terrain-only; R3 dropped the conforming split from the production path).

// ---- SC2.3 core helpers (not for clients) ------------------------------------------------------------------------------
namespace detail {
using exact::Mul;
using exact::Cmp;

struct I256 { uint64_t w[ 4 ]; };                     // two's complement, w[ 0 ] least significant (SC2.2: four 64-bit limbs)

// I128. Add, Sub, Neg and Shl wrap modulo 2^128 (callers stay inside the budget); no function has undefined behaviour.
inline I128     FromI64( int64_t v );
inline I128     Add( I128 a, I128 b );
inline I128     Sub( I128 a, I128 b );
inline I128     Neg( I128 a );
inline int      Sign( I128 a );                       // -1, 0, +1
inline I128     MulI64( I128 a, int64_t b, bool* overflow );   // exact a * b; sets *overflow (never clears it) if it leaves I128
inline I128     Shl( I128 a, uint32_t s );            // s < 128
inline I128     Shr( I128 a, uint32_t s );            // s < 128, arithmetic: floor( a / 2^s )
inline I128     DivFloor( I128 n, I128 d );           // floor( n / d ); d != 0 and not ( n = -2^127, d = -1 )
inline I128     Gcd( I128 a, I128 b );                // >= 0, Gcd( 0, 0 ) = 0; |a|, |b| < 2^127
inline bool     FitsI64( I128 a );

// I256 (schoolbook).
inline I256     Mul( I128 a, I128 b );                // exact
inline I256     Add( I256 a, I256 b );                // wraps modulo 2^256
inline I256     Sub( I256 a, I256 b );                // wraps modulo 2^256
inline int      Cmp( I256 a, I256 b );                // -1, 0, +1
inline int      Sign( I256 a );                       // -1, 0, +1
inline I256     DivFloor( I256 n, I256 d );           // floor( n / d ); d != 0 and not ( n = -2^255, d = -1 )
inline I256     Widen( I128 a );                      // WP2.0 addition: sign extension
inline bool     Narrow( I256 a, I128* out );          // WP2.0 addition: false (out untouched) when a does not fit I128

// int64.
inline uint64_t AbsU64( int64_t v );                  // WP2.0 addition: |v|, exact for INT64_MIN
inline uint64_t Gcd64( uint64_t a, uint64_t b );      // Gcd64( 0, 0 ) = 0

// Canonical forms (TC2).
// Key of a x + b y + c z = d: divide by g = gcd(|a|, |b|, |c|), canonical sign; *orient (may be null) = +1 when the key equals
// (a, b, c, d) / g, -1 when it is its negation. (a, b, c) = 0: DEGENERATE; g does not divide d (no integer point): BADINPUT;
// key outside the budget: OUT_OF_RANGE.
inline Status   CanonPlane( I128 a, I128 b, I128 c, I128 d, Plane* key, int* orient );
// (x/w, y/w, z/w) divided by gcd(x, y, z, w), w made positive. w = 0: DEGENERATE; outside the RPoint budget: OUT_OF_RANGE.
inline Status   CanonPoint( I128 x, I128 y, I128 z, I128 w, RPoint* out );
// -1, 0, +1 of p[ axis ] / p.w against q[ axis ] / q.w (axis 0 = x, 1 = y, 2 = z), cross-multiplied; w >= 1.
inline int      CmpCoord( const RPoint& p, const RPoint& q, int axis );
// The plane F(h, w) f - F(f, w) h (F = a x + b y + c z - d) through f cap h and the integer point w, canonicalized (orient
// dropped). Zero plane (w on f and h both, or f = h): DEGENERATE; w outside the Point budget or key outside it: OUT_OF_RANGE.
inline Status   Pencil( const Plane& f, const Plane& h, const Point& w, Plane* out );
// Line key: dir = the primitive integer direction with first non-zero component positive; (x, y, z, w) = the canonical
// rational point (gcd 1, w > 0) where the line meets the coordinate plane normal to its dominant axis (largest |dir|, ties
// to the lowest axis), so that coordinate is 0. Two collinear segments have equal keys. p = q: DEGENERATE; dir outside
// int64: OUT_OF_RANGE.
struct LineKey  { int64_t dir[ 3 ]; I128 x, y, z, w; };
inline Status   MakeLineKey( const RPoint& p, const RPoint& q, LineKey* out );
inline int      CmpLineKey( const LineKey& a, const LineKey& b );   // total order: dir[ 0 .. 2 ], x, y, z, w; 0 iff the same line

} // namespace detail

} // namespace exact

#endif // EXACT_PART_C0_DECLS_H

// ExactCore part C1 -- keys, points and portable integers (M2.1).
// Arithmetic uses unsigned limbs throughout. Unsigned division and magnitude gcd
// also cover the signed minima, without ever forming their signed absolute value.
#ifndef EXACT_PART_C1_ARITH_H
#define EXACT_PART_C1_ARITH_H

#include <cstdint>
#include <cstddef>
#include <cmath>

namespace exact {
namespace detail {

// Converting a high-bit-set unsigned limb with a cast is implementation-defined
// in C++17. Both casts here are in range, and the subtraction is representable.
inline int64_t SignedLimb( uint64_t v ) {
    return v <= UINT64_C(0x7fffffffffffffff) ? static_cast<int64_t>( v ) :
        -1 - static_cast<int64_t>( ~v );
}

template <size_t N> struct Words { uint64_t w[N]; };

template <size_t N> inline int UnsignedCmp( const Words<N>& a, const Words<N>& b ) {
    for ( size_t i = N; i != 0; --i ) {
        if ( a.w[i - 1] != b.w[i - 1] ) { return a.w[i - 1] < b.w[i - 1] ? -1 : 1; }
    }
    return 0;
}
template <size_t N> inline Words<N> WordAdd( Words<N> a, const Words<N>& b ) {
    uint64_t carry = 0;
    for ( size_t i = 0; i < N; ++i ) {
        const uint64_t s = a.w[i] + b.w[i];
        const uint64_t t = s + carry;
        carry = static_cast<uint64_t>( s < a.w[i] || t < s );
        a.w[i] = t;
    }
    return a;
}
template <size_t N> inline Words<N> WordSub( Words<N> a, const Words<N>& b ) {
    uint64_t borrow = 0;
    for ( size_t i = 0; i < N; ++i ) {
        const uint64_t s = a.w[i] - b.w[i];
        const uint64_t t = s - borrow;
        borrow = static_cast<uint64_t>( a.w[i] < b.w[i] || s < borrow );
        a.w[i] = t;
    }
    return a;
}
template <size_t N> inline Words<N> WordNeg( Words<N> a ) {
    Words<N> one = {}; one.w[0] = 1;
    for ( size_t i = 0; i < N; ++i ) { a.w[i] = ~a.w[i]; }
    return WordAdd( a, one );
}
template <size_t N> inline Words<N> WordShl( const Words<N>& a, uint32_t s ) {
    Words<N> out = {};
    const size_t whole = s / 64;
    const uint32_t bits = s % 64;
    for ( size_t i = whole; i < N; ++i ) {
        out.w[i] = a.w[i - whole] << bits;
        if ( bits != 0 && i > whole ) { out.w[i] |= a.w[i - whole - 1] >> ( 64 - bits ); }
    }
    return out;
}
template <size_t N> inline Words<N> WordShr( const Words<N>& a, uint32_t s ) {
    Words<N> out = {};
    const size_t whole = s / 64;
    const uint32_t bits = s % 64;
    for ( size_t i = 0; i + whole < N; ++i ) {
        out.w[i] = a.w[i + whole] >> bits;
        if ( bits != 0 && i + whole + 1 < N ) { out.w[i] |= a.w[i + whole + 1] << ( 64 - bits ); }
    }
    return out;
}
template <size_t N> inline uint32_t WordBits( const Words<N>& a ) {
    for ( size_t i = N; i != 0; --i ) {
        if ( a.w[i - 1] != 0 ) {
            uint64_t v = a.w[i - 1];
            uint32_t bits = 0;
            while ( v != 0 ) { ++bits; v >>= 1; }
            return static_cast<uint32_t>( ( i - 1 ) * 64 ) + bits;
        }
    }
    return 0;
}
// Align the divisor's highest bit, then subtract and shift down. All shifts
// preserve the unsigned divisor, and no extra carry bit in a remainder is needed.
template <size_t N> inline Words<N> UnsignedDiv( Words<N> n, const Words<N>& d, Words<N>* rem ) {
    Words<N> q = {};
    if ( UnsignedCmp( n, d ) >= 0 ) {
        uint32_t shift = WordBits( n ) - WordBits( d );
        Words<N> step = WordShl( d, shift );
        for ( ;; ) {
            if ( UnsignedCmp( n, step ) >= 0 ) {
                n = WordSub( n, step );
                q.w[shift / 64] |= UINT64_C(1) << ( shift % 64 );
            }
            if ( shift == 0 ) { break; }
            --shift;
            step = WordShr( step, 1 );
        }
    }
    *rem = n;
    return q;
}
template <size_t N> inline Words<N> UnsignedGcd( Words<N> a, Words<N> b ) {
    while ( WordBits( b ) != 0 ) {
        Words<N> rem;
        UnsignedDiv( a, b, &rem );
        a = b; b = rem;
    }
    return a;
}
template <size_t N> inline Words<N> SignedDiv( Words<N> n, Words<N> d ) {
    const bool ns = ( n.w[N - 1] >> 63 ) != 0;
    const bool ds = ( d.w[N - 1] >> 63 ) != 0;
    if ( ns ) { n = WordNeg( n ); }
    if ( ds ) { d = WordNeg( d ); }
    Words<N> rem;
    Words<N> q = UnsignedDiv( n, d, &rem );
    if ( ns != ds ) {
        q = WordNeg( q );
        if ( WordBits( rem ) != 0 ) { Words<N> one = {}; one.w[0] = 1; q = WordSub( q, one ); }
    }
    return q;
}
inline Words<2> Bits128( I128 a ) { return {{ a.lo, static_cast<uint64_t>( a.hi ) }}; }
inline I128 Value128( const Words<2>& a ) { return { a.w[0], SignedLimb( a.w[1] ) }; }
inline Words<4> Bits256( I256 a ) { return {{ a.w[0], a.w[1], a.w[2], a.w[3] }}; }
inline I256 Value256( const Words<4>& a ) { return {{ a.w[0], a.w[1], a.w[2], a.w[3] }}; }
inline Words<2> Magnitude( I128 a ) { return a.hi < 0 ? WordNeg( Bits128( a ) ) : Bits128( a ); }

inline uint64_t AbsU64( int64_t v ) {
    const uint64_t u = static_cast<uint64_t>( v );
    return v < 0 ? UINT64_C(0) - u : u;
}
inline uint64_t Gcd64( uint64_t a, uint64_t b ) {
    while ( b != 0 ) { const uint64_t r = a % b; a = b; b = r; }
    return a;
}
inline I128 FromI64( int64_t v ) { return { static_cast<uint64_t>( v ), v < 0 ? -1 : 0 }; }
inline I128 Add( I128 a, I128 b ) { return Value128( WordAdd( Bits128( a ), Bits128( b ) ) ); }
inline I128 Sub( I128 a, I128 b ) { return Value128( WordSub( Bits128( a ), Bits128( b ) ) ); }
inline I128 Neg( I128 a ) { return Value128( WordNeg( Bits128( a ) ) ); }
inline int Sign( I128 a ) { return a.hi < 0 ? -1 : ( a.hi != 0 || a.lo != 0 ? 1 : 0 ); }
inline I128 Shl( I128 a, uint32_t s ) { return Value128( WordShl( Bits128( a ), s ) ); }
inline I128 Shr( I128 a, uint32_t s ) {
    Words<2> words = Bits128( a );
    if ( a.hi >= 0 ) { return Value128( WordShr( words, s ) ); }
    // Complement, logical shift, complement implements floor division for negatives.
    words.w[0] = ~words.w[0]; words.w[1] = ~words.w[1];
    words = WordShr( words, s );
    words.w[0] = ~words.w[0]; words.w[1] = ~words.w[1];
    return Value128( words );
}
inline I128 DivFloor( I128 n, I128 d ) { return Value128( SignedDiv( Bits128( n ), Bits128( d ) ) ); }
inline I128 Gcd( I128 a, I128 b ) { return Value128( UnsignedGcd( Magnitude( a ), Magnitude( b ) ) ); }
inline bool FitsI64( I128 a ) {
    return ( a.hi == 0 && a.lo <= UINT64_C(0x7fffffffffffffff) ) ||
        ( a.hi == -1 && a.lo >= UINT64_C(0x8000000000000000) );
}
inline I256 Widen( I128 a ) {
    const uint64_t fill = a.hi < 0 ? UINT64_MAX : 0;
    return {{ a.lo, static_cast<uint64_t>( a.hi ), fill, fill }};
}
inline bool Narrow( I256 a, I128* out ) {
    const uint64_t fill = ( a.w[1] >> 63 ) != 0 ? UINT64_MAX : 0;
    if ( a.w[2] != fill || a.w[3] != fill ) { return false; }
    *out = { a.w[0], SignedLimb( a.w[1] ) };
    return true;
}
inline I256 Add( I256 a, I256 b ) { return Value256( WordAdd( Bits256( a ), Bits256( b ) ) ); }
inline I256 Sub( I256 a, I256 b ) { return Value256( WordSub( Bits256( a ), Bits256( b ) ) ); }
inline int Cmp( I256 a, I256 b ) {
    const bool as = ( a.w[3] >> 63 ) != 0, bs = ( b.w[3] >> 63 ) != 0;
    return as != bs ? ( as ? -1 : 1 ) : UnsignedCmp( Bits256( a ), Bits256( b ) );
}
inline int Sign( I256 a ) {
    return ( a.w[3] >> 63 ) != 0 ? -1 : ( ( a.w[0] | a.w[1] | a.w[2] | a.w[3] ) != 0 ? 1 : 0 );
}
inline I256 DivFloor( I256 n, I256 d ) { return Value256( SignedDiv( Bits256( n ), Bits256( d ) ) ); }
// Base 2^32 schoolbook: product + digit + carry <= 2^64 - 1.
inline I256 Mul( I128 a, I128 b ) {
    const Words<2> ua = Magnitude( a ), ub = Magnitude( b );
    uint64_t ad[4], bd[4], digits[8] = {};
    for ( uint32_t i = 0; i < 4; ++i ) {
        ad[i] = ( ua.w[i / 2] >> ( ( i % 2 ) * 32 ) ) & UINT64_C(0xffffffff);
        bd[i] = ( ub.w[i / 2] >> ( ( i % 2 ) * 32 ) ) & UINT64_C(0xffffffff);
    }
    for ( uint32_t i = 0; i < 4; ++i ) {
        uint64_t carry = 0;
        for ( uint32_t j = 0; j < 4; ++j ) {
            const uint64_t t = ad[i] * bd[j] + digits[i + j] + carry;
            digits[i + j] = t & UINT64_C(0xffffffff);
            carry = t >> 32;
        }
        digits[i + 4] = carry;
    }
    Words<4> result = {};
    for ( uint32_t i = 0; i < 4; ++i ) { result.w[i] = digits[2 * i] | ( digits[2 * i + 1] << 32 ); }
    if ( ( a.hi < 0 ) != ( b.hi < 0 ) ) { result = WordNeg( result ); }
    return Value256( result );
}
inline I128 MulI64( I128 a, int64_t b, bool* overflow ) {
    const I256 wide = Mul( a, FromI64( b ) );
    I128 out = { wide.w[0], SignedLimb( wide.w[1] ) };
    if ( !Narrow( wide, &out ) ) { *overflow = true; }
    return out; // Low 128 bits on failure; the caller's sticky flag records it.
}

inline bool PointBudget( const Point& p ) {
    return AbsU64( p.x ) <= 132096 && AbsU64( p.y ) <= 132096 && AbsU64( p.z ) < ( UINT64_C(1) << 18 );
}
inline bool PlaneBudget( const Plane& p ) {
    return AbsU64( p.a ) < ( UINT64_C(1) << 31 ) && AbsU64( p.b ) < ( UINT64_C(1) << 31 ) &&
        AbsU64( p.c ) < ( UINT64_C(1) << 31 ) && AbsU64( p.d ) < ( UINT64_C(1) << 50 );
}
inline bool RPointBudget( const RPoint& p ) {
    return AbsU64( p.x ) < ( UINT64_C(1) << 56 ) && AbsU64( p.y ) < ( UINT64_C(1) << 56 ) &&
        AbsU64( p.z ) < ( UINT64_C(1) << 56 ) && p.w >= 1 && static_cast<uint64_t>( p.w ) < ( UINT64_C(1) << 37 );
}
// Divide magnitudes before imposing the output budget. This admits very large
// unreduced inputs, including MIN128, when their canonical form is small.
inline bool ReducedMagnitude( I128 value, const Words<2>& g, uint64_t limit, uint64_t* out ) {
    Words<2> rem;
    const Words<2> q = UnsignedDiv( Magnitude( value ), g, &rem );
    if ( q.w[1] != 0 || q.w[0] >= limit ) { return false; }
    *out = q.w[0];
    return true;
}
inline Status CanonPlane( I128 a, I128 b, I128 c, I128 d, Plane* key, int* orient ) {
    const Words<2> g = UnsignedGcd( UnsignedGcd( Magnitude( a ), Magnitude( b ) ), Magnitude( c ) );
    if ( WordBits( g ) == 0 ) { return DEGENERATE; }
    Words<2> rem;
    UnsignedDiv( Magnitude( d ), g, &rem );
    if ( WordBits( rem ) != 0 ) { return BADINPUT; }
    uint64_t av, bv, cv, dv;
    if ( !ReducedMagnitude( a, g, UINT64_C(1) << 31, &av ) ||
         !ReducedMagnitude( b, g, UINT64_C(1) << 31, &bv ) ||
         !ReducedMagnitude( c, g, UINT64_C(1) << 31, &cv ) ||
         !ReducedMagnitude( d, g, UINT64_C(1) << 50, &dv ) ) { return OUT_OF_RANGE; }
    const int sign = Sign( c ) != 0 ? Sign( c ) : ( Sign( b ) != 0 ? Sign( b ) : Sign( a ) );
    const Plane result = { static_cast<int64_t>( av ) * Sign( a ) * sign,
        static_cast<int64_t>( bv ) * Sign( b ) * sign, static_cast<int64_t>( cv ) * Sign( c ) * sign,
        static_cast<int64_t>( dv ) * Sign( d ) * sign };
    *key = result;
    if ( orient != nullptr ) { *orient = sign; }
    return OK;
}
inline Status CanonPoint( I128 x, I128 y, I128 z, I128 w, RPoint* out ) {
    if ( Sign( w ) == 0 ) { return DEGENERATE; }
    const Words<2> g = UnsignedGcd( UnsignedGcd( Magnitude( x ), Magnitude( y ) ),
        UnsignedGcd( Magnitude( z ), Magnitude( w ) ) );
    uint64_t xv, yv, zv, wv;
    if ( !ReducedMagnitude( x, g, UINT64_C(1) << 56, &xv ) ||
         !ReducedMagnitude( y, g, UINT64_C(1) << 56, &yv ) ||
         !ReducedMagnitude( z, g, UINT64_C(1) << 56, &zv ) ||
         !ReducedMagnitude( w, g, UINT64_C(1) << 37, &wv ) ) { return OUT_OF_RANGE; }
    const int sign = Sign( w );
    *out = { static_cast<int64_t>( xv ) * Sign( x ) * sign, static_cast<int64_t>( yv ) * Sign( y ) * sign,
        static_cast<int64_t>( zv ) * Sign( z ) * sign, static_cast<int64_t>( wv ) };
    return OK;
}
inline int64_t Coordinate( const RPoint& p, int axis ) { return axis == 0 ? p.x : ( axis == 1 ? p.y : p.z ); }
inline int CmpCoord( const RPoint& p, const RPoint& q, int axis ) {
    return exact::Cmp( exact::Mul( Coordinate( p, axis ), q.w ), exact::Mul( Coordinate( q, axis ), p.w ) );
}
inline I128 Determinant( int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f,
                         int64_t g, int64_t h, int64_t i, bool* overflow ) {
    return Add( Sub( MulI64( Sub( exact::Mul( e, i ), exact::Mul( f, h ) ), a, overflow ),
        MulI64( Sub( exact::Mul( d, i ), exact::Mul( f, g ) ), b, overflow ) ),
        MulI64( Sub( exact::Mul( d, h ), exact::Mul( e, g ) ), c, overflow ) );
}
inline Status Pencil( const Plane& f, const Plane& h, const Point& w, Plane* out ) {
    if ( !PointBudget( w ) || !PlaneBudget( f ) || !PlaneBudget( h ) ) { return OUT_OF_RANGE; }
    // With these budgets each term and their sum have magnitude below 2^52.
    const int64_t fh = h.a * w.x + h.b * w.y + h.c * w.z - h.d;
    const int64_t ff = f.a * w.x + f.b * w.y + f.c * w.z - f.d;
    return CanonPlane( Sub( exact::Mul( fh, f.a ), exact::Mul( ff, h.a ) ),
        Sub( exact::Mul( fh, f.b ), exact::Mul( ff, h.b ) ),
        Sub( exact::Mul( fh, f.c ), exact::Mul( ff, h.c ) ),
        Sub( exact::Mul( fh, f.d ), exact::Mul( ff, h.d ) ), out, nullptr );
}
inline I128 DivideMagnitude( I128 value, const Words<2>& g ) {
    Words<2> rem;
    Words<2> q = UnsignedDiv( Magnitude( value ), g, &rem );
    if ( value.hi < 0 ) { q = WordNeg( q ); }
    return Value128( q );
}
inline Status MakeLineKey( const RPoint& p, const RPoint& q, LineKey* out ) {
    I128 dir[3];
    Words<2> g = {};
    for ( int i = 0; i < 3; ++i ) {
        dir[i] = Sub( exact::Mul( Coordinate( q, i ), p.w ), exact::Mul( Coordinate( p, i ), q.w ) );
        g = UnsignedGcd( g, Magnitude( dir[i] ) );
    }
    if ( WordBits( g ) == 0 ) { return DEGENERATE; }
    int first = 0;
    while ( Sign( dir[first] ) == 0 ) { ++first; }
    const bool flip = Sign( dir[first] ) < 0;
    LineKey result = {};
    int axis = 0;
    for ( int i = 0; i < 3; ++i ) {
        dir[i] = DivideMagnitude( dir[i], g );
        if ( flip ) { dir[i] = Neg( dir[i] ); }
        if ( !FitsI64( dir[i] ) ) { return OUT_OF_RANGE; }
        result.dir[i] = SignedLimb( dir[i].lo );
        if ( AbsU64( result.dir[i] ) > AbsU64( result.dir[axis] ) ) { axis = i; }
    }
    I128 coord[4];
    for ( int i = 0; i < 3; ++i ) {
        coord[i] = Sub( exact::Mul( Coordinate( p, i ), result.dir[axis] ),
            exact::Mul( Coordinate( p, axis ), result.dir[i] ) );
    }
    coord[3] = exact::Mul( p.w, result.dir[axis] );
    g = UnsignedGcd( UnsignedGcd( Magnitude( coord[0] ), Magnitude( coord[1] ) ),
        UnsignedGcd( Magnitude( coord[2] ), Magnitude( coord[3] ) ) );
    const bool pointFlip = Sign( coord[3] ) < 0;
    for ( int i = 0; i < 4; ++i ) {
        coord[i] = DivideMagnitude( coord[i], g );
        if ( pointFlip ) { coord[i] = Neg( coord[i] ); }
    }
    result.x = coord[0]; result.y = coord[1]; result.z = coord[2]; result.w = coord[3];
    *out = result;
    return OK;
}
inline int CmpLineKey( const LineKey& a, const LineKey& b ) {
    for ( int i = 0; i < 3; ++i ) {
        if ( a.dir[i] != b.dir[i] ) { return a.dir[i] < b.dir[i] ? -1 : 1; }
    }
    int cmp = exact::Cmp( a.x, b.x ); if ( cmp != 0 ) { return cmp; }
    cmp = exact::Cmp( a.y, b.y ); if ( cmp != 0 ) { return cmp; }
    cmp = exact::Cmp( a.z, b.z ); if ( cmp != 0 ) { return cmp; }
    return exact::Cmp( a.w, b.w );
}

// e = floor(log2(n/d)); m = roundEven((n/d)*2^(precision-1-e)).
// The shifted numerator needs at most 116 bits, even for full int64 inputs.
// m is representable in the target type (also when rounding carries a bit),
// and ldexp only scales it within the normal exponent range.
template <typename T, int Precision> inline T RoundedRatio( int64_t value, int64_t denominator ) {
    if ( value == 0 ) { return T(0); }
    Words<2> n = {{ AbsU64( value ), 0 }}, d = {{ static_cast<uint64_t>( denominator ), 0 }};
    int exponent = static_cast<int>( WordBits( n ) ) - static_cast<int>( WordBits( d ) );
    if ( exponent >= 0 ) {
        if ( UnsignedCmp( n, WordShl( d, static_cast<uint32_t>( exponent ) ) ) < 0 ) { --exponent; }
    } else {
        if ( UnsignedCmp( WordShl( n, static_cast<uint32_t>( -exponent ) ), d ) < 0 ) { --exponent; }
    }
    const int shift = Precision - 1 - exponent;
    if ( shift >= 0 ) { n = WordShl( n, static_cast<uint32_t>( shift ) ); }
    else { d = WordShl( d, static_cast<uint32_t>( -shift ) ); }
    Words<2> remainder;
    const Words<2> quotient = UnsignedDiv( n, d, &remainder );
    uint64_t mantissa = quotient.w[0];
    const int half = UnsignedCmp( remainder, WordSub( d, remainder ) );
    if ( half > 0 || ( half == 0 && ( mantissa & 1 ) != 0 ) ) { ++mantissa; }
    const T result = std::ldexp( static_cast<T>( mantissa ), -shift );
    return value < 0 ? -result : result;
}
struct CrcTable { uint32_t values[256]; };
inline constexpr CrcTable BuildCrcTable() {
    CrcTable table = {};
    for ( uint32_t i = 0; i < 256; ++i ) {
        uint32_t value = i;
        for ( int bit = 0; bit < 8; ++bit ) { value = ( value >> 1 ) ^ ( ( value & 1 ) != 0 ? UINT32_C(0xedb88320) : 0 ); }
        table.values[i] = value;
    }
    return table;
}
inline constexpr CrcTable crcTable = BuildCrcTable();

} // namespace detail

inline I128 Mul( int64_t a, int64_t b ) {
    // Four base-2^32 products, with every intermediate fitting uint64.
    const uint64_t ua = detail::AbsU64( a ), ub = detail::AbsU64( b );
    const uint64_t mask = UINT64_C(0xffffffff);
    const uint64_t low = ( ua & mask ) * ( ub & mask );
    const uint64_t middle = ( ua >> 32 ) * ( ub & mask ) + ( low >> 32 );
    const uint64_t top = ( ua & mask ) * ( ub >> 32 ) + ( middle & mask );
    I128 result = { ( top << 32 ) | ( low & mask ),
        detail::SignedLimb( ( ua >> 32 ) * ( ub >> 32 ) + ( middle >> 32 ) + ( top >> 32 ) ) };
    if ( ( a < 0 ) != ( b < 0 ) ) { result = detail::Neg( result ); }
    return result;
}
inline int Cmp( I128 a, I128 b ) {
    if ( a.hi != b.hi ) { return a.hi < b.hi ? -1 : 1; }
    return a.lo == b.lo ? 0 : ( a.lo < b.lo ? -1 : 1 );
}
inline Status PlaneFromPoints( const Point& p0, const Point& p1, const Point& p2, Plane* key, int* orient ) {
    if ( !detail::PointBudget( p0 ) || !detail::PointBudget( p1 ) || !detail::PointBudget( p2 ) ) { return OUT_OF_RANGE; }
    const int64_t ux = p1.x - p0.x, uy = p1.y - p0.y, uz = p1.z - p0.z;
    const int64_t vx = p2.x - p0.x, vy = p2.y - p0.y, vz = p2.z - p0.z;
    // Point differences are below 2^20; cross components and this dot fit int64.
    const int64_t a = uy * vz - uz * vy, b = uz * vx - ux * vz, c = ux * vy - uy * vx;
    const I128 d = detail::Add( detail::Add( Mul( a, p0.x ), Mul( b, p0.y ) ), Mul( c, p0.z ) );
    return detail::CanonPlane( detail::FromI64( a ), detail::FromI64( b ), detail::FromI64( c ), d, key, orient );
}
inline int Side( const Plane& key, const RPoint& p ) {
    const I128 ax = Mul( key.a, p.x ), by = Mul( key.b, p.y ), cz = Mul( key.c, p.z ), dw = Mul( key.d, p.w );
    if ( detail::PlaneBudget( key ) && detail::RPointBudget( p ) ) {
        return detail::Sign( detail::Sub( detail::Add( detail::Add( ax, by ), cz ), dw ) );
    }
    return detail::Sign( detail::Sub( detail::Add( detail::Add( detail::Widen( ax ), detail::Widen( by ) ),
        detail::Widen( cz ) ), detail::Widen( dw ) ) );
}
inline Status Intersect3( const Plane& p, const Plane& q, const Plane& r, RPoint* out ) {
    if ( !detail::PlaneBudget( p ) || !detail::PlaneBudget( q ) || !detail::PlaneBudget( r ) ) { return OUT_OF_RANGE; }
    bool overflow = false;
    const I128 w = detail::Determinant( p.a, p.b, p.c, q.a, q.b, q.c, r.a, r.b, r.c, &overflow );
    if ( detail::Sign( w ) == 0 ) { return DEGENERATE; }
    const I128 x = detail::Determinant( p.d, p.b, p.c, q.d, q.b, q.c, r.d, r.b, r.c, &overflow );
    const I128 y = detail::Determinant( p.a, p.d, p.c, q.a, q.d, q.c, r.a, r.d, r.c, &overflow );
    const I128 z = detail::Determinant( p.a, p.b, p.d, q.a, q.b, q.d, r.a, r.b, r.d, &overflow );
    if ( overflow ) { return OUT_OF_RANGE; }
    return detail::CanonPoint( x, y, z, w, out );
}
inline void ToFloat( const RPoint& p, float out[3] ) {
    out[0] = detail::RoundedRatio<float, 24>( p.x, p.w );
    out[1] = detail::RoundedRatio<float, 24>( p.y, p.w );
    out[2] = detail::RoundedRatio<float, 24>( p.z, p.w );
}
inline void ToDouble( const RPoint& p, double out[3] ) {
    out[0] = detail::RoundedRatio<double, 53>( p.x, p.w );
    out[1] = detail::RoundedRatio<double, 53>( p.y, p.w );
    out[2] = detail::RoundedRatio<double, 53>( p.z, p.w );
}
inline uint32_t Crc32( uint32_t crc, const void* data, size_t bytes ) {
    const unsigned char* input = static_cast<const unsigned char*>( data );
    crc ^= UINT32_C(0xffffffff);
    for ( size_t i = 0; i < bytes; ++i ) { crc = detail::crcTable.values[( crc ^ input[i] ) & 255] ^ ( crc >> 8 ); }
    return crc ^ UINT32_C(0xffffffff);
}
inline uint32_t PlaneHash( const Plane& key ) {
    const int64_t values[4] = { key.a, key.b, key.c, key.d };
    unsigned char bytes[32];
    for ( uint32_t i = 0; i < 4; ++i ) {
        const uint64_t word = static_cast<uint64_t>( values[i] );
        for ( uint32_t j = 0; j < 8; ++j ) { bytes[8 * i + j] = static_cast<unsigned char>( ( word >> ( 8 * j ) ) & 255 ); }
    }
    return Crc32( 0, bytes, 32 );
}

} // namespace exact

#endif // EXACT_PART_C1_ARITH_H

// ExactCore part C2 -- canonical lattice triples and the engine float plane (M2.2).
#ifndef EXACT_PART_C2_TRIPLE_H
#define EXACT_PART_C2_TRIPLE_H

#include <cstdint>
#include <cstddef>
#include <cmath>

namespace exact {
namespace detail {

// All narrowing below has a mathematical bound at its call site. It is not a
// fallible range check: only the public Plane and final coordinate budgets fail.
inline I128 TripleLow128( I256 a ) { return { a.w[0], SignedLimb( a.w[1] ) }; }
inline int64_t TripleLow64( I256 a ) { return SignedLimb( a.w[0] ); }
inline I256 TripleNeg( I256 a ) { return Sub( I256{}, a ); }
inline I256 TripleDot( const Point& a, const Point& b ) {
    // Every component is below 2^63; each product fits I128, their sum I256.
    return Add( Add( Widen( exact::Mul( a.x, b.x ) ), Widen( exact::Mul( a.y, b.y ) ) ),
        Widen( exact::Mul( a.z, b.z ) ) );
}
inline Point TripleNegPoint( const Point& p ) { return { -p.x, -p.y, -p.z }; }
inline bool TripleFirstNegative( const Point& p ) {
    return ( p.x != 0 ? p.x : ( p.y != 0 ? p.y : p.z ) ) < 0;
}
inline bool TripleLexLess( const Point& a, const Point& b ) {
    return a.x != b.x ? a.x < b.x : ( a.y != b.y ? a.y < b.y : a.z < b.z );
}

inline int64_t TripleBezout( int64_t a, int64_t b, int64_t* s, int64_t* t ) {
    // |a|, |b| < 2^31. Euclidean remainders and coefficient magnitudes stay
    // <= max(|a|,|b|); even the unreduced q*coefficient is below 2^62, and
    // its subtraction below 2^63. The caller excludes a=b=0.
    int64_t r0 = static_cast<int64_t>( AbsU64( a ) ), r1 = static_cast<int64_t>( AbsU64( b ) );
    int64_t s0 = 1, s1 = 0, t0 = 0, t1 = 1;
    while ( r1 != 0 ) {
        const int64_t q = r0 / r1;
        const int64_t r2 = r0 - q * r1, s2 = s0 - q * s1, t2 = t0 - q * t1;
        r0 = r1; r1 = r2; s0 = s1; s1 = s2; t0 = t1; t1 = t2;
    }
    *s = a < 0 ? -s0 : s0;
    *t = b < 0 ? -t0 : t0;
    return r0;
}

inline int64_t TripleShear( I256 dot, I256 norm ) {
    // ceil(dot/norm - 1/2), retaining the positive half-boundary. During
    // reduction |v| < 2^63, |u| >= 1, so the quotient fits int64.
    return TripleLow64( TripleNeg( DivFloor( Sub( norm, Add( dot, dot ) ), Add( norm, norm ) ) ) );
}
inline Point TripleSubtractMultiple( const Point& v, int64_t m, const Point& u ) {
    // |m|, |u_i| < 2^63; products and subtractions fit I128. Gauss reduction
    // never increases the largest norm (<2^63), hence final components fit.
    return { SignedLimb( Sub( FromI64( v.x ), exact::Mul( m, u.x ) ).lo ),
        SignedLimb( Sub( FromI64( v.y ), exact::Mul( m, u.y ) ).lo ),
        SignedLimb( Sub( FromI64( v.z ), exact::Mul( m, u.z ) ).lo ) };
}

inline void TripleBasis( const Plane& key, Point* outU, Point* outV, Point* outE ) {
    Point u, v, e;
    if ( key.a == 0 && key.b == 0 ) {
        u = { 1, 0, 0 }; v = { 0, 1, 0 }; e = { 0, 0, 1 };
    } else {
        int64_t s, t, r, z;
        const int64_t g = TripleBezout( key.a, key.b, &s, &t );
        TripleBezout( g, key.c, &r, &z );
        // Bezout coefficients <2^31: products <2^62. These give u x v=n
        // and n.e=1. Initial Euclidean norms <2^63 (squares <2^126).
        u = { key.b / g, -key.a / g, 0 };
        v = { s * key.c, t * key.c, -g };
        e = { s * r, t * r, z };
    }
    for ( ;; ) {
        I256 a = TripleDot( u, u ), b = TripleDot( v, v );
        if ( Cmp( a, b ) > 0 ) { const Point w = u; u = v; v = w; a = b; }
        const int64_t m = TripleShear( TripleDot( u, v ), a );
        if ( m == 0 ) { break; }
        v = TripleSubtractMultiple( v, m, u );
    }

    // Put A=|u|², B=|v|², D=u.v, N=|n|²<3*2^62. Reducedness gives
    // N=AB-D² >= 3AB/4, hence A<2^32 and B<2^64. Components <2^32;
    // sums/differences below 2^33. Every shortest vector is among these four
    // directions (and their negatives). Each companion preserves a basis.
    const Point candidates[4] = { u, v, { u.x + v.x, u.y + v.y, u.z + v.z },
        { u.x - v.x, u.y - v.y, u.z - v.z } };
    const Point companions[4] = { v, u, v, v };
    const I256 shortest = TripleDot( u, u );
    Point best = TripleFirstNegative( u ) ? TripleNegPoint( u ) : u;
    Point companion = v;
    for ( int i = 1; i < 4; ++i ) {
        Point p = candidates[i];
        if ( Cmp( TripleDot( p, p ), shortest ) != 0 ) { continue; }
        if ( TripleFirstNegative( p ) ) { p = TripleNegPoint( p ); }
        if ( TripleLexLess( p, best ) ) { best = p; companion = companions[i]; }
    }
    u = best; v = companion;
    // Cross terms <2^65, and the result is exactly +/-n. The last nonzero
    // coordinate of a canonical n is positive, so its sign decides orientation.
    const I128 cross = key.c != 0 ? Sub( exact::Mul( u.x, v.y ), exact::Mul( u.y, v.x ) ) :
        ( key.b != 0 ? Sub( exact::Mul( u.z, v.x ), exact::Mul( u.x, v.z ) ) :
          Sub( exact::Mul( u.y, v.z ), exact::Mul( u.z, v.y ) ) );
    if ( Sign( cross ) < 0 ) { v = TripleNegPoint( v ); }
    v = TripleSubtractMultiple( v, TripleShear( TripleDot( u, v ), shortest ), u );
    *outU = u; *outV = v; *outE = e;
}

inline void TripleProjection( const Point& e, const Point& u, const Point& v,
                              I256* alpha, I256* beta ) {
    // Here |e_i|<2^62, |u_i|,|v_i|<2^32. All dot sums <2^96 and Gram
    // entries <2^64 fit I128; products and differences are below 2^161.
    const I128 eu = TripleLow128( TripleDot( e, u ) ), ev = TripleLow128( TripleDot( e, v ) );
    const I128 a = TripleLow128( TripleDot( u, u ) ), b = TripleLow128( TripleDot( v, v ) );
    const I128 dot = TripleLow128( TripleDot( u, v ) );
    *alpha = Sub( Mul( eu, b ), Mul( ev, dot ) );
    *beta = Sub( Mul( ev, a ), Mul( eu, dot ) );
}
inline I256 TripleRound( I256 numerator, I256 denominator ) {
    // floor(n/d+1/2); twice the largest numerator here is below 2^162.
    return DivFloor( Add( Add( numerator, numerator ), denominator ), Add( denominator, denominator ) );
}
inline Point TripleReduceOrigin( const Point& e, const Point& u, const Point& v, I256 n2 ) {
    I256 alpha, beta;
    TripleProjection( e, u, v, &alpha, &beta );
    // Dual basis lengths <=2/(sqrt(3)|u|), and |e|<2^63: rounded
    // coefficients <2^64, fitting I128. Each product below is <2^96.
    const I128 ru = TripleLow128( TripleRound( alpha, n2 ) );
    const I128 rv = TripleLow128( TripleRound( beta, n2 ) );
    // e' = n/N + residual_u*u + residual_v*v, both residuals in [-1/2,1/2).
    // Thus |e'| <= 1+(|u|+|v|)/2 <2^33, so final narrowing is exact.
    return { TripleLow64( Sub( Sub( Widen( FromI64( e.x ) ), Mul( ru, FromI64( u.x ) ) ), Mul( rv, FromI64( v.x ) ) ) ),
        TripleLow64( Sub( Sub( Widen( FromI64( e.y ) ), Mul( ru, FromI64( u.y ) ) ), Mul( rv, FromI64( v.y ) ) ) ),
        TripleLow64( Sub( Sub( Widen( FromI64( e.z ) ), Mul( ru, FromI64( u.z ) ) ), Mul( rv, FromI64( v.z ) ) ) ) };
}

inline float TripleFloatAdd( float a, float b ) { volatile float r = a + b; return r; }
inline float TripleFloatSub( float a, float b ) { volatile float r = a - b; return r; }
inline float TripleFloatMul( float a, float b ) { volatile float r = a * b; return r; }
inline float TripleFloatDiv( float a, float b ) { volatile float r = a / b; return r; }

inline void TripleFixNormal( float& x, float& y, float& z ) {
    // rbdoom-p2b-s1/neo/idlib/math/Vector.h:644-740, identical branch order.
    if ( x == 0.0f ) {
        if ( y == 0.0f ) {
            if ( z > 0.0f ) { if ( z != 1.0f ) { z = 1.0f; return; } }
            else { if ( z != -1.0f ) { z = -1.0f; return; } }
            return;
        } else if ( z == 0.0f ) {
            if ( y > 0.0f ) { if ( y != 1.0f ) { y = 1.0f; return; } }
            else { if ( y != -1.0f ) { y = -1.0f; return; } }
            return;
        }
    } else if ( y == 0.0f ) {
        if ( z == 0.0f ) {
            if ( x > 0.0f ) { if ( x != 1.0f ) { x = 1.0f; return; } }
            else { if ( x != -1.0f ) { x = -1.0f; return; } }
            return;
        }
    }
    if ( std::fabs( x ) == 1.0f ) {
        if ( y != 0.0f || z != 0.0f ) { y = z = 0.0f; return; }
        return;
    } else if ( std::fabs( y ) == 1.0f ) {
        if ( x != 0.0f || z != 0.0f ) { x = z = 0.0f; return; }
        return;
    } else if ( std::fabs( z ) == 1.0f ) {
        if ( x != 0.0f || y != 0.0f ) { x = y = 0.0f; return; }
        return;
    }
}

} // namespace detail

inline Status CanonicalTriple( const Plane& key, int orient, Triple* out ) {
    if ( orient != 1 && orient != -1 ) { return BADINPUT; }
    const uint64_t g = detail::Gcd64( detail::Gcd64( detail::AbsU64( key.a ), detail::AbsU64( key.b ) ),
        detail::AbsU64( key.c ) );
    if ( g != 1 || !( key.c > 0 || ( key.c == 0 && ( key.b > 0 || ( key.b == 0 && key.a > 0 ) ) ) ) ) {
        return BADINPUT;
    }
    if ( !detail::PlaneBudget( key ) ) { return OUT_OF_RANGE; }
    Point u, v, e;
    detail::TripleBasis( key, &u, &v, &e );
    const Point n = { key.a, key.b, key.c };
    const detail::I256 n2 = detail::TripleDot( n, n );
    e = detail::TripleReduceOrigin( e, u, v, n2 );
    detail::I256 alpha, beta;
    detail::TripleProjection( e, u, v, &alpha, &beta );
    // After reducing e, |alpha|,|beta| <= N/2 <2^63. Scaling by |d|<2^50
    // gives <2^113, and rounding coefficients of -d*alpha/N gives <2^50.
    const detail::I256 da = detail::Mul( detail::TripleLow128( alpha ), detail::FromI64( -key.d ) );
    const detail::I256 db = detail::Mul( detail::TripleLow128( beta ), detail::FromI64( -key.d ) );
    const int64_t ru = detail::TripleLow64( detail::TripleRound( da, n2 ) );
    const int64_t rv = detail::TripleLow64( detail::TripleRound( db, n2 ) );
    // Q=d*e and both corrections are <2^83, summed in I128. Their result
    // P0=F+delta_u*u+delta_v*v has |delta|<=1/2 and |F|<=|d|, hence
    // |P0|<2^51. Adding basis components <2^32 still stays below 2^52.
    const Point p = {
        detail::SignedLimb( detail::Add( detail::Add( Mul( key.d, e.x ), Mul( ru, u.x ) ), Mul( rv, v.x ) ).lo ),
        detail::SignedLimb( detail::Add( detail::Add( Mul( key.d, e.y ), Mul( ru, u.y ) ), Mul( rv, v.y ) ).lo ),
        detail::SignedLimb( detail::Add( detail::Add( Mul( key.d, e.z ), Mul( ru, u.z ) ), Mul( rv, v.z ) ).lo ) };
    Triple result = {{ { p.x + u.x, p.y + u.y, p.z + u.z }, p, { p.x + v.x, p.y + v.y, p.z + v.z } }};
    if ( orient == -1 ) { const Point swap = result.p[0]; result.p[0] = result.p[2]; result.p[2] = swap; }
    for ( int i = 0; i < 3; ++i ) {
        if ( detail::AbsU64( result.p[i].x ) >= ( UINT64_C(1) << 24 ) ||
             detail::AbsU64( result.p[i].y ) >= ( UINT64_C(1) << 24 ) ||
             detail::AbsU64( result.p[i].z ) >= ( UINT64_C(1) << 24 ) ) { return OUT_OF_RANGE; }
    }
    *out = result;
    return OK;
}

inline void EngineFloatPlane( const Triple& t, float out[4] ) {
    // Plane.h:325-334, Vector.h:515-523,763-766,795-804. Volatile stores
    // explicitly round every arithmetic operation to binary32 and prevent FMA.
    const float px = static_cast<float>( t.p[1].x ), py = static_cast<float>( t.p[1].y ), pz = static_cast<float>( t.p[1].z );
    const float ux = detail::TripleFloatSub( static_cast<float>( t.p[0].x ), px );
    const float uy = detail::TripleFloatSub( static_cast<float>( t.p[0].y ), py );
    const float uz = detail::TripleFloatSub( static_cast<float>( t.p[0].z ), pz );
    const float vx = detail::TripleFloatSub( static_cast<float>( t.p[2].x ), px );
    const float vy = detail::TripleFloatSub( static_cast<float>( t.p[2].y ), py );
    const float vz = detail::TripleFloatSub( static_cast<float>( t.p[2].z ), pz );
    float x = detail::TripleFloatSub( detail::TripleFloatMul( uy, vz ), detail::TripleFloatMul( uz, vy ) );
    float y = detail::TripleFloatSub( detail::TripleFloatMul( uz, vx ), detail::TripleFloatMul( ux, vz ) );
    float z = detail::TripleFloatSub( detail::TripleFloatMul( ux, vy ), detail::TripleFloatMul( uy, vx ) );
    const float sqr = detail::TripleFloatAdd( detail::TripleFloatAdd( detail::TripleFloatMul( x, x ),
        detail::TripleFloatMul( y, y ) ), detail::TripleFloatMul( z, z ) );
    // Math.h:527-531; Math.cpp:50-52. std::sqrt(float) is the sqrtf overload.
    volatile float inv = sqr > 0x1p-126f ? std::sqrt( detail::TripleFloatDiv( 1.0f, sqr ) ) : 1e30f;
    x = detail::TripleFloatMul( x, inv ); y = detail::TripleFloatMul( y, inv ); z = detail::TripleFloatMul( z, inv );
    const float length = detail::TripleFloatMul( inv, sqr );
    // Plane.h:285-299: fixing runs even when length is zero. In that case
    // FromPoints leaves d unassigned; the replica's explicit convention is +0.
    detail::TripleFixNormal( x, y, z );
    const float d = length == 0.0f ? 0.0f : -detail::TripleFloatAdd(
        detail::TripleFloatAdd( detail::TripleFloatMul( x, px ), detail::TripleFloatMul( y, py ) ),
        detail::TripleFloatMul( z, pz ) );
    out[0] = x; out[1] = y; out[2] = z; out[3] = d;
}

} // namespace exact

#endif // EXACT_PART_C2_TRIPLE_H

#endif // EXACT_CORE_H
