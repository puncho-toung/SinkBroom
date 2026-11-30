#include "TerrainSweep.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace terrainedit {
namespace sweep_detail {
// Derivation: each side partitions Z into alternating air/solid affine strips.
// A label pair is the intersection of two strips and 0<=t<=1. It is convex:
// at most two lower and two upper support lines plus two vertical supports,
// hence <=6 vertices. Restrict t by all lower<=upper inequalities, then walk
// max(lower) left-to-right and min(upper) right-to-left. No clipping/epsilon,
// global breakpoint subdivisions, or non-convex merging is needed.
// A line crossing solves da+(db-da)t=0 => t=da/(da-db). With q<2^17,
// z numerator <2^35, and homogeneous shoelace numerator <2^53, denominator
// <2^35. Multiplying one area term by an edge component <=1024 stays <2^63.
// Sums need not fit ONE int64 fraction: use the exact sum-of-Rats API.
int64_t Abs( int64_t v ) { return v < 0 ? -v : v; }
int64_t Gcd( int64_t a, int64_t b ) {
    while ( b ) { const int64_t r = a % b; a = b; b = r; } return a;
}
bool Product( int64_t a, int64_t b, int64_t* out ) {
    if ( a == INT64_MIN || b == INT64_MIN ) { return false; }
    if ( b && Abs( a ) > INT64_MAX / Abs( b ) ) { return false; }
    *out = a * b; return true;
}
bool Sum( int64_t a, int64_t b, int64_t* out ) {
    if ( ( b > 0 && a > INT64_MAX - b ) || ( b < 0 && a < -INT64_MAX - b ) ) { return false; }
    *out = a + b; return true;
}
struct Line { int64_t a, b; };
Rat At( Line l, Rat t ) { return MakeRat( l.a * t.q + ( l.b - l.a ) * t.p, t.q ); }
Rat Crossing( Line a, Line b ) { return MakeRat( a.a - b.a, ( a.a - b.a ) - ( a.b - b.b ) ); }
struct Strip { bool solid, lo, hi; Line lower, upper; uint32_t id; uint8_t gap; };
Strip Interval( const EdgeSide& side, uint32_t i ) {
    Strip r{}; r.solid = ( i & 1 ) != 0; r.id = UINT32_MAX; r.gap = 255;
    const uint32_t k = i / 2;
    if ( r.solid ) {
        r.lo = r.hi = true; r.lower = { side.trace[k][0], side.trace[k][1] };
        r.upper = { side.trace[k][2], side.trace[k][3] }; r.id = side.spanId[k];
    } else {
        r.gap = uint8_t( k ); r.lo = k != 0; r.hi = k != side.n;
        if ( r.lo ) { r.lower = { side.trace[k - 1][2], side.trace[k - 1][3] }; }
        if ( r.hi ) { r.upper = { side.trace[k][0], side.trace[k][1] }; }
    }
    return r;
}
bool Valid( const EdgeSide& s ) {
    if ( s.n > 254 || ( s.n && ( !s.trace || !s.spanId ) ) ) { return false; }
    for ( uint32_t i = 0; i < s.n; ++i ) {
        if ( s.spanId[i] == UINT32_MAX ) { return false; }
        for ( uint32_t j = 0; j < i; ++j ) { if ( s.spanId[i] == s.spanId[j] ) { return false; } }
        for ( int j = 0; j < 4; ++j ) {
            if ( s.trace[i][j] <= -262144 || s.trace[i][j] >= 262144 ) { return false; }
        }
        for ( int j = 0; j < 2; ++j ) {
            if ( s.trace[i][j] > s.trace[i][j + 2] || ( i && s.trace[i - 1][j + 2] > s.trace[i][j] ) ) { return false; }
        }
    }
    return true;
}
bool BoundedCrossings( const EdgeSide& L, const EdgeSide& R ) {
    std::vector<Line> lines;
    for ( const EdgeSide* side : { &L, &R } ) {
        for ( uint32_t i = 0; i < side->n; ++i ) {
            lines.push_back( { side->trace[i][0], side->trace[i][1] } );
            lines.push_back( { side->trace[i][2], side->trace[i][3] } );
        }
    }
    for ( size_t i = 0; i < lines.size(); ++i ) {
        for ( size_t j = 0; j < i; ++j ) {
            const Rat t = Crossing( lines[i], lines[j] );
            if ( t.q && t.p >= 0 && t.p <= t.q && t.q >= 131072 ) { return false; }
        }
    }
    return true;
}
void Vertex( EdgePiece* p, Rat t, Rat z ) {
    if ( p->nv && CompareRat( t, p->t[p->nv - 1] ) == 0 && CompareRat( z, p->z[p->nv - 1] ) == 0 ) { return; }
    p->t[p->nv] = t; p->z[p->nv++] = z;
}
Rat Envelope( const Line* l, int n, Rat t, bool lower ) {
    Rat z = At( l[0], t );
    if ( n == 2 ) {
        const Rat w = At( l[1], t );
        if ( ( CompareRat( w, z ) > 0 ) == lower && CompareRat( w, z ) != 0 ) { z = w; }
    }
    return z;
}
bool Region( Strip L, Strip R, EdgePiece* p ) {
    Line low[2]{}, high[2]{}; int nl = 0, nh = 0;
    for ( const Strip* s : { &L, &R } ) {
        if ( s->lo ) { low[nl++] = s->lower; } if ( s->hi ) { high[nh++] = s->upper; }
    }
    if ( !nl || !nh ) { return false; } // Unbounded exterior air has no finite polygon.
    Rat a{ 0, 1 }, b{ 1, 1 };
    for ( int i = 0; i < nl; ++i ) {
        for ( int j = 0; j < nh; ++j ) {
            const int64_t da = high[j].a - low[i].a, db = high[j].b - low[i].b;
            if ( da < 0 && db < 0 ) { return false; }
            if ( da < 0 ) { const Rat t = Crossing( low[i], high[j] ); if ( CompareRat( a, t ) < 0 ) { a = t; } }
            if ( db < 0 ) { const Rat t = Crossing( low[i], high[j] ); if ( CompareRat( b, t ) > 0 ) { b = t; } }
        }
    }
    if ( CompareRat( a, b ) >= 0 ) { return false; }
    const Rat mid = MakeRat( a.p + b.p, a.q + b.q ); // Interior mediant, q<2^18.
    if ( CompareRat( Envelope( low, nl, mid, true ), Envelope( high, nh, mid, false ) ) >= 0 ) { return false; }
    *p = {}; p->spanL = L.id; p->spanR = R.id; p->gapL = L.gap; p->gapR = R.gap;
    p->kind = L.solid ? ( R.solid ? BURIED : EXPOSED_L ) : ( R.solid ? EXPOSED_R : APERTURE );
    Vertex( p, a, Envelope( low, nl, a, true ) );
    if ( nl == 2 ) {
        const Rat t = Crossing( low[0], low[1] );
        if ( t.q && CompareRat( a, t ) < 0 && CompareRat( t, b ) < 0 ) { Vertex( p, t, At( low[0], t ) ); }
    }
    Vertex( p, b, Envelope( low, nl, b, true ) );
    Vertex( p, b, Envelope( high, nh, b, false ) );
    if ( nh == 2 ) {
        const Rat t = Crossing( high[0], high[1] );
        if ( t.q && CompareRat( a, t ) < 0 && CompareRat( t, b ) < 0 ) { Vertex( p, t, At( high[0], t ) ); }
    }
    Vertex( p, a, Envelope( high, nh, a, false ) );
    if ( p->nv > 1 && CompareRat( p->t[0], p->t[p->nv - 1] ) == 0 && CompareRat( p->z[0], p->z[p->nv - 1] ) == 0 ) { --p->nv; }
    return true;
}
Rat Wedge( const EdgePiece& p, unsigned i ) {
    const unsigned j = ( i + 1 ) % p.nv;
    const int64_t wi = p.t[i].q, wj = p.t[j].q;
    const int64_t yi = p.z[i].p * ( wi / p.z[i].q ), yj = p.z[j].p * ( wj / p.z[j].q );
    return MakeRat( p.t[i].p * yj - yi * p.t[j].p, 2 * wi * wj );
}
} // namespace sweep_detail

Rat MakeRat( int64_t p, int64_t q ) {
    if ( !q || p == INT64_MIN || q == INT64_MIN ) { return { 0, 0 }; }
    if ( q < 0 ) { p = -p; q = -q; }
    const int64_t g = sweep_detail::Gcd( sweep_detail::Abs( p ), q ); return { p / g, q / g };
}
Rat AddRat( Rat a, Rat b ) {
    if ( a.q <= 0 || b.q <= 0 || a.p == INT64_MIN || b.p == INT64_MIN ) { return { 0, 0 }; }
    const int64_t g = sweep_detail::Gcd( a.q, b.q ); int64_t x, y, n, d;
    if ( !sweep_detail::Product( a.p, b.q / g, &x ) || !sweep_detail::Product( b.p, a.q / g, &y ) || !sweep_detail::Sum( x, y, &n ) ) { return { 0, 0 }; }
    const int64_t h = sweep_detail::Gcd( sweep_detail::Abs( n ), g );
    if ( !sweep_detail::Product( a.q / h, b.q / g, &d ) ) { return { 0, 0 }; }
    return MakeRat( n / h, d );
}
Rat SubRat( Rat a, Rat b ) {
    if ( b.p == INT64_MIN ) { return { 0, 0 }; } b.p = -b.p; return AddRat( a, b );
}
Rat MulRat( Rat a, Rat b ) {
    if ( a.q <= 0 || b.q <= 0 || a.p == INT64_MIN || b.p == INT64_MIN ) { return { 0, 0 }; }
    const int64_t g = sweep_detail::Gcd( sweep_detail::Abs( a.p ), b.q );
    const int64_t h = sweep_detail::Gcd( sweep_detail::Abs( b.p ), a.q ); int64_t p, q;
    if ( !sweep_detail::Product( a.p / g, b.p / h, &p ) || !sweep_detail::Product( a.q / h, b.q / g, &q ) ) { return { 0, 0 }; }
    return MakeRat( p, q );
}
int CompareRat( Rat a, Rat b ) {
    if ( a.p < 0 && b.p >= 0 ) { return -1; } if ( a.p >= 0 && b.p < 0 ) { return 1; }
    int sign = a.p < 0 ? -1 : 1;
    uint64_t ap = a.p < 0 ? uint64_t( -( a.p + 1 ) ) + 1 : uint64_t( a.p );
    uint64_t bp = b.p < 0 ? uint64_t( -( b.p + 1 ) ) + 1 : uint64_t( b.p );
    uint64_t aq = uint64_t( a.q ), bq = uint64_t( b.q );
    for ( ;; ) {
        const uint64_t x = ap / aq, y = bp / bq;
        if ( x != y ) { return x < y ? -sign : sign; }
        const uint64_t r = ap % aq, s = bp % bq;
        if ( !r || !s ) { return r == s ? 0 : ( !r ? -sign : sign ); }
        ap = aq; aq = r; bp = bq; bq = s; sign = -sign;
    }
}
uint32_t SweepEdge( const EdgeSide& L, const EdgeSide& R, EdgePiece* out, uint32_t cap ) {
    using namespace sweep_detail;
    if ( !Valid( L ) || !Valid( R ) || !BoundedCrossings( L, R ) ) { return UINT32_MAX; }
    std::vector<EdgePiece> pieces;
    // Identical partitions need no pair enumeration: all spans buried, finite gaps open.
    bool identical = L.n == R.n;
    for ( uint32_t i = 0; identical && i < L.n; ++i ) {
        for ( int j = 0; j < 4; ++j ) { if ( L.trace[i][j] != R.trace[i][j] ) { identical = false; } }
    }
    for ( uint32_t i = 0; i <= 2 * L.n; ++i ) {
        const Strip l = Interval( L, i );
        const uint32_t first = identical ? i : 0, end = identical ? i : 2 * R.n;
        for ( uint32_t j = first; j <= end; ++j ) {
            EdgePiece p{}; if ( Region( l, Interval( R, j ), &p ) ) { pieces.push_back( p ); }
        }
    }
    std::sort( pieces.begin(), pieces.end(), []( const EdgePiece& a, const EdgePiece& b ) {
        const int ct = CompareRat( a.t[0], b.t[0] ), cz = CompareRat( a.z[0], b.z[0] );
        if ( ct ) { return ct < 0; } if ( cz ) { return cz < 0; }
        if ( a.kind != b.kind ) { return a.kind < b.kind; }
        if ( a.spanL != b.spanL ) { return a.spanL < b.spanL; } if ( a.spanR != b.spanR ) { return a.spanR < b.spanR; }
        if ( a.gapL != b.gapL ) { return a.gapL < b.gapL; } return a.gapR < b.gapR;
    } );
    if ( out ) { for ( size_t i = 0; i < pieces.size() && i < cap; ++i ) { out[i] = pieces[i]; } }
    return uint32_t( pieces.size() );
}
void PolygonAreaTerms( const EdgePiece& piece, std::vector<Rat>* terms ) {
    if ( !terms ) { return; } terms->clear();
    for ( unsigned i = 0; i < piece.nv; ++i ) { const Rat r = sweep_detail::Wedge( piece, i ); if ( r.p ) { terms->push_back( r ); } }
}
void VectorAreaTerms( const EdgePiece& piece, int32_t dx, int32_t dy, std::vector<RatVec3>* terms ) {
    if ( !terms ) { return; } terms->clear();
    for ( unsigned i = 0; i < piece.nv; ++i ) {
        const Rat r = sweep_detail::Wedge( piece, i );
        if ( r.p ) { terms->push_back( { MulRat( r, { dy, 1 } ), MulRat( r, { -int64_t( dx ), 1 } ), { 0, 1 } } ); }
    }
}
Rat PolygonArea( const EdgePiece& piece ) {
    Rat sum{ 0, 1 }; for ( unsigned i = 0; i < piece.nv; ++i ) { sum = AddRat( sum, sweep_detail::Wedge( piece, i ) ); } return sum;
}
RatVec3 VectorArea( const EdgePiece& piece, int32_t dx, int32_t dy ) {
    const Rat a = PolygonArea( piece ); return { MulRat( a, { dy, 1 } ), MulRat( a, { -int64_t( dx ), 1 } ), { 0, 1 } };
}
} // namespace terrainedit

// PREVIEW_IMPLEMENTATION -- maintained by the preview work package below.

namespace terrainedit {
namespace preview_detail {
// Derivation: a CCW cap's cross product is twice its vector area. A side's
// parameterization P=(a.x+t*dx,a.y+t*dy,z) has cross product (dy,-dx,0),
// so CCW (t,z) fans face right. Union-find over matching cap edges computes
// connected smoothing fans, cutting any edge marked as a crease on either cap.
// Sample classes use map XYZ plus rank among equal-Z samples, as in SC3.6.
// All geometry below is int64/rational. Only final mesh positions, unit normals
// (sqrt), and UVs are converted to floating point. Coordinates obey TC1; local
// differences <=65535, cap crosses <2^25, smoothing sums <2^45. Band midpoint
// denominators <2^35 and line evaluations <2^54. No allocation except vectors.
// Editor validation intentionally permits unreferenced samples. It checks
// storage, IDs, geometry and lexical materials, not engine material declarations
// or publication-only global TC4 rules. Zero displacement and equal-step tile
// seams are required; worldspace never implicitly clips this core.

struct V3 { int64_t x, y, z; };
struct ClassKey { int64_t x, y, z; uint32_t rank; };
struct SampleRef { uint32_t id, vertex, rank; const ESample* sample; };
struct TileData { std::vector<SampleRef> samples; };
struct Edge { uint16_t tile; uint32_t tri; uint8_t k; int32_t ax, ay, bx, by; };
struct Cap {
    uint16_t tile; uint32_t tri; const ESpan* span; uint8_t role;
    V3 p[3], normal; ClassKey key[3]; const ESample* sample[3];
};
struct Context { std::vector<TileData> tile; std::vector<Edge> edges; std::vector<Cap> caps; };
struct Trace { int32_t z[4]; };
struct Traces {
    std::vector<Trace> trace; std::vector<uint32_t> ids;
    EdgeSide View() const {
        static_assert( sizeof( Trace ) == sizeof( int32_t ) * 4, "contiguous trace" );
        return { uint32_t( trace.size() ), reinterpret_cast<const int32_t (*)[4]>( trace.data() ), ids.data() };
    }
};

int64_t Abs64( int64_t a ) { return a < 0 ? -a : a; }
V3 Cross( V3 a, V3 b ) { return { a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x }; }
V3 Minus( V3 a, V3 b ) { return { a.x-b.x, a.y-b.y, a.z-b.z }; }
V3 Negate( V3 a ) { return { -a.x, -a.y, -a.z }; }
bool KeyLess( const ClassKey& a, const ClassKey& b ) {
    if ( a.x != b.x ) { return a.x < b.x; } if ( a.y != b.y ) { return a.y < b.y; }
    if ( a.z != b.z ) { return a.z < b.z; } return a.rank < b.rank;
}
bool KeyEqual( const ClassKey& a, const ClassKey& b ) { return !KeyLess( a, b ) && !KeyLess( b, a ); }
const SampleRef* Find( const TileData& td, uint32_t id ) {
    const auto at = std::lower_bound( td.samples.begin(), td.samples.end(), id,
        []( const SampleRef& a, uint32_t b ) { return a.id < b; } );
    return at != td.samples.end() && at->id == id ? &*at : nullptr;
}
void Vertices( const ETile& t, uint32_t triangle, uint32_t v[3] ) {
    const uint32_t column = triangle / 2, sw = ( column / t.N ) * ( t.N + 1u ) + column % t.N;
    const uint32_t se = sw + 1, nw = sw + t.N + 1u, ne = nw + 1;
    if ( t.diag[column] == 0 ) {
        v[0] = sw; v[1] = triangle % 2 ? ne : se; v[2] = triangle % 2 ? nw : ne;
    } else {
        v[0] = triangle % 2 ? se : sw; v[1] = triangle % 2 ? ne : se; v[2] = nw;
    }
}
bool MaterialValid( const std::string& s ) {
    if ( s.empty() ) { return false; }
    for ( size_t i = 0; i < s.size(); ++i ) {
        const unsigned char c = static_cast<unsigned char>( s[i] );
        if ( !( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || c == '_' ||
                ( i && ( ( c >= '0' && c <= '9' ) || c == '/' || c == '.' || c == '-' ) ) ) ) { return false; }
    }
    return true;
}
int32_t TileCoord( uint32_t value ) { return value < 32768u ? int32_t( value ) : int32_t( value ) - 65536; }

bool Validate( const EditSet& s, Context* out ) {
    if ( s.tiles.size() > 65536u ) { return false; }
    out->tile.resize( s.tiles.size() );
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
        if ( !s.tiles[ti] || ( ti && s.tiles[ti-1]->tileId >= s.tiles[ti]->tileId ) ) { return false; }
        const ETile& t = *s.tiles[ti]; TileData& td = out->tile[ti];
        if ( ( t.step != 128 && t.step != 256 ) || uint32_t( t.N ) * t.step != 1024u ) { return false; }
        const size_t columns = size_t( t.N ) * t.N, vertices = size_t( t.N + 1u ) * ( t.N + 1u );
        if ( t.diag.size() != columns || t.colFlags.size() != columns || t.colGen.size() != columns ||
             t.tri.size() != columns * 2 || t.vert.size() != vertices || t.mats.empty() || t.mats.size() > 255 ) { return false; }
        if ( int64_t( TileCoord( t.tileId & 65535u ) ) * 1024 != t.origin[0] ||
             int64_t( TileCoord( t.tileId >> 16 ) ) * 1024 != t.origin[1] ||
             Abs64( t.origin[0] ) > 130048 || Abs64( t.origin[1] ) > 130048 || Abs64( t.origin[2] ) > 131072 ) { return false; }
        for ( const std::string& material : t.mats ) { if ( !MaterialValid( material ) ) { return false; } }
        uint32_t maxSample = 0, maxSpan = 0;
        for ( uint32_t vi = 0; vi < vertices; ++vi ) {
            uint32_t rank = 0;
            for ( size_t j = 0; j < t.vert[vi].size(); ++j ) {
                const ESample& v = t.vert[vi][j];
                if ( !v.id || v.id == UINT32_MAX || ( v.flags & ~1u ) ||
                     v.x != int32_t( vi % ( t.N + 1u ) ) * t.step || v.y != int32_t( vi / ( t.N + 1u ) ) * t.step ||
                     Abs64( int64_t( t.origin[2] ) + v.z ) >= 262144 ) { return false; }
                if ( j ) {
                    const ESample& previous = t.vert[vi][j-1];
                    if ( previous.z > v.z || ( previous.z == v.z && previous.id >= v.id ) ) { return false; }
                    rank = previous.z == v.z ? rank + 1u : 0u;
                }
                maxSample = std::max( maxSample, v.id ); td.samples.push_back( { v.id, vi, rank, &v } );
            }
        }
        if ( td.samples.size() > 65535u || t.nextSampleId <= maxSample ) { return false; }
        std::sort( td.samples.begin(), td.samples.end(), []( const SampleRef& a, const SampleRef& b ) { return a.id < b.id; } );
        for ( size_t i = 1; i < td.samples.size(); ++i ) { if ( td.samples[i-1].id == td.samples[i].id ) { return false; } }
        std::vector<uint32_t> spanIds;
        for ( uint32_t column = 0; column < columns; ++column ) {
            const uint8_t flags = t.colFlags[column];
            if ( t.diag[column] > 1 || ( flags & ~3u ) || ( ( flags & 2 ) && !( flags & 1 ) ) ||
                 ( ( flags & 1 ) && ( !t.tri[column*2].empty() || !t.tri[column*2+1].empty() ) ) ) { return false; }
            if ( flags & 1 ) {
                const uint32_t sw = ( column / t.N ) * ( t.N + 1u ) + column % t.N;
                const uint32_t corners[4] = { sw, sw+1, sw+t.N+1u, sw+t.N+2u };
                for ( uint32_t corner : corners ) {
                    for ( const ESample& sample : t.vert[corner] ) { if ( !( sample.flags & 1u ) ) { return false; } }
                }
            }
        }
        for ( uint32_t tr = 0; tr < t.tri.size(); ++tr ) {
            if ( t.tri[tr].size() > 16u ) { return false; }
            uint32_t vertex[3]; Vertices( t, tr, vertex ); const ESpan* previous = nullptr;
            for ( const ESpan& span : t.tri[tr] ) {
                if ( !span.id || span.id == UINT32_MAX || ( span.flags & ~63u ) ) { return false; }
                int64_t sum = 0, maximum = 0; bool touching = previous != nullptr;
                for ( unsigned k = 0; k < 3; ++k ) {
                    if ( span.mat[k] >= t.mats.size() ) { return false; }
                    const SampleRef* b = Find( td, span.smp[k] ), *u = Find( td, span.smp[k+3] );
                    if ( !b || !u || b->vertex != vertex[k] || u->vertex != vertex[k] ) { return false; }
                    const int64_t height = int64_t( u->sample->z ) - b->sample->z;
                    if ( height < 0 || ( !height && b->id != u->id ) ) { return false; }
                    sum += height; maximum = std::max( maximum, height );
                    if ( previous ) {
                        const SampleRef* below = Find( td, previous->smp[k+3] );
                        const int64_t gap = int64_t( b->sample->z ) - below->sample->z;
                        if ( gap < 0 || ( !gap && b->id != below->id ) ) { return false; }
                        touching = touching && !gap;
                    }
                }
                if ( maximum < 4 || int64_t( t.step ) * t.step * sum < 6 || touching ) { return false; }
                maxSpan = std::max( maxSpan, span.id ); spanIds.push_back( span.id ); previous = &span;
            }
        }
        if ( spanIds.size() > 65535u || t.nextSpanId <= maxSpan ) { return false; }
        std::sort( spanIds.begin(), spanIds.end() );
        for ( size_t i = 1; i < spanIds.size(); ++i ) { if ( spanIds[i-1] == spanIds[i] ) { return false; } }
        for ( size_t j = 0; j < ti; ++j ) {
            const ETile& other = *s.tiles[j];
            const int64_t dx = Abs64( int64_t( t.origin[0] ) - other.origin[0] ), dy = Abs64( int64_t( t.origin[1] ) - other.origin[1] );
            if ( ( ( dx == 1024 && !dy ) || ( dy == 1024 && !dx ) ) && t.step != other.step ) { return false; }
        }
    }
    return true;
}

void EdgeKey( const Edge& e, int32_t key[4] ) {
    const bool forward = e.ax < e.bx || ( e.ax == e.bx && e.ay < e.by );
    key[0] = forward ? e.ax : e.bx; key[1] = forward ? e.ay : e.by;
    key[2] = forward ? e.bx : e.ax; key[3] = forward ? e.by : e.ay;
}
bool SameEdge( const Edge& a, const Edge& b ) {
    int32_t ka[4], kb[4]; EdgeKey( a, ka ); EdgeKey( b, kb );
    return ka[0] == kb[0] && ka[1] == kb[1] && ka[2] == kb[2] && ka[3] == kb[3];
}
void MakeEdges( const EditSet& s, Context* context ) {
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
        const ETile& t = *s.tiles[ti];
        for ( uint32_t tr = 0; tr < t.tri.size(); ++tr ) {
            uint32_t v[3]; Vertices( t, tr, v );
            for ( uint8_t k = 0; k < 3; ++k ) {
                const uint32_t a = v[k], b = v[( k + 1 ) % 3];
                context->edges.push_back( { uint16_t( ti ), tr, k,
                    t.origin[0] + int32_t( a % ( t.N + 1u ) ) * t.step,
                    t.origin[1] + int32_t( a / ( t.N + 1u ) ) * t.step,
                    t.origin[0] + int32_t( b % ( t.N + 1u ) ) * t.step,
                    t.origin[1] + int32_t( b / ( t.N + 1u ) ) * t.step } );
            }
        }
    }
    std::sort( context->edges.begin(), context->edges.end(), []( const Edge& a, const Edge& b ) {
        int32_t ka[4], kb[4]; EdgeKey( a, ka ); EdgeKey( b, kb );
        for ( unsigned k = 0; k < 4; ++k ) { if ( ka[k] != kb[k] ) { return ka[k] < kb[k]; } }
        if ( a.tile != b.tile ) { return a.tile < b.tile; }
        return a.tri != b.tri ? a.tri < b.tri : a.k < b.k;
    } );
}
void MakeTraces( const EditSet& s, const Context& c, const Edge* e, bool reverse, Traces* out ) {
    if ( !e ) { return; } const ETile& tile = *s.tiles[e->tile]; const TileData& td = c.tile[e->tile];
    const unsigned a = reverse ? ( e->k + 1u ) % 3 : e->k, b = reverse ? e->k : ( e->k + 1u ) % 3;
    for ( const ESpan& span : tile.tri[e->tri] ) {
        Trace trace{}; const unsigned indices[4] = { a, b, a+3, b+3 };
        for ( unsigned k = 0; k < 4; ++k ) { trace.z[k] = tile.origin[2] + Find( td, span.smp[indices[k]] )->sample->z; }
        out->trace.push_back( trace ); out->ids.push_back( span.id );
    }
}
const ESpan* SpanById( const EditSet& s, const Edge& edge, uint32_t id ) {
    for ( const ESpan& span : s.tiles[edge.tile]->tri[edge.tri] ) { if ( span.id == id ) { return &span; } }
    return nullptr;
}

void MakeCaps( const EditSet& s, Context* c ) {
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
        const ETile& t = *s.tiles[ti];
        for ( uint32_t tr = 0; tr < t.tri.size(); ++tr ) {
            for ( const ESpan& span : t.tri[tr] ) {
                for ( uint8_t role = 0; role < 2; ++role ) {
                    Cap cap{}; cap.tile = uint16_t( ti ); cap.tri = tr; cap.span = &span; cap.role = role;
                    for ( unsigned k = 0; k < 3; ++k ) {
                        const SampleRef& v = *Find( c->tile[ti], span.smp[k+( role ? 0 : 3 )] ); cap.sample[k] = v.sample;
                        cap.p[k] = { int64_t( t.origin[0] ) + v.sample->x, int64_t( t.origin[1] ) + v.sample->y, int64_t( t.origin[2] ) + v.sample->z };
                        cap.key[k] = { cap.p[k].x, cap.p[k].y, cap.p[k].z, v.rank };
                    }
                    cap.normal = Cross( Minus( cap.p[1], cap.p[0] ), Minus( cap.p[2], cap.p[0] ) );
                    if ( role ) { cap.normal = Negate( cap.normal ); } c->caps.push_back( cap );
                }
            }
        }
    }
}
uint32_t Root( std::vector<uint32_t>* parent, uint32_t node ) {
    uint32_t root = node; while ( ( *parent )[root] != root ) { root = ( *parent )[root]; }
    while ( ( *parent )[node] != node ) { const uint32_t next = ( *parent )[node]; ( *parent )[node] = root; node = next; } return root;
}
struct CapEdge { ClassKey a, b; uint32_t ca, na, nb; uint8_t role; bool crease; };
void CapNormals( const Context& c, std::vector<V3>* out ) {
    std::vector<uint32_t> parent( c.caps.size() * 3 );
    for ( uint32_t i = 0; i < parent.size(); ++i ) { parent[i] = i; }
    std::vector<CapEdge> edges;
    for ( uint32_t ci = 0; ci < c.caps.size(); ++ci ) {
        const Cap& cap = c.caps[ci];
        for ( unsigned k = 0; k < 3; ++k ) {
            const unsigned j = ( k + 1 ) % 3; const bool forward = KeyLess( cap.key[k], cap.key[j] );
            edges.push_back( { forward ? cap.key[k] : cap.key[j], forward ? cap.key[j] : cap.key[k], ci,
                ci*3+( forward ? k : j ), ci*3+( forward ? j : k ), cap.role,
                ( cap.span->flags & ( 1u << ( k + ( cap.role ? 3u : 0u ) ) ) ) != 0 } );
        }
    }
    std::sort( edges.begin(), edges.end(), []( const CapEdge& a, const CapEdge& b ) {
        if ( a.role != b.role ) { return a.role < b.role; }
        if ( !KeyEqual( a.a, b.a ) ) { return KeyLess( a.a, b.a ); }
        if ( !KeyEqual( a.b, b.b ) ) { return KeyLess( a.b, b.b ); } return a.ca < b.ca;
    } );
    for ( size_t i = 0; i < edges.size(); ) {
        size_t end = i + 1;
        while ( end < edges.size() && edges[end].role == edges[i].role && KeyEqual( edges[end].a, edges[i].a ) && KeyEqual( edges[end].b, edges[i].b ) ) { ++end; }
        for ( size_t a = i; a < end; ++a ) { for ( size_t b = a + 1; b < end; ++b ) {
            if ( edges[a].crease || edges[b].crease ) { continue; }
            ( parent )[Root( &parent, edges[b].na )] = Root( &parent, edges[a].na );
            ( parent )[Root( &parent, edges[b].nb )] = Root( &parent, edges[a].nb );
        } }
        i = end;
    }
    std::vector<V3> sum( parent.size(), V3{ 0, 0, 0 } );
    for ( uint32_t i = 0; i < parent.size(); ++i ) {
        const V3 n = c.caps[i/3].normal; V3& dst = sum[Root( &parent, i )]; dst.x += n.x; dst.y += n.y; dst.z += n.z;
    }
    out->resize( parent.size() ); for ( uint32_t i = 0; i < parent.size(); ++i ) { ( *out )[i] = sum[Root( &parent, i )]; }
}
void Unit( V3 n, float out[3] ) {
    // Normalization is exclusively an output conversion, not a geometry test.
    const double x = double( n.x ), y = double( n.y ), z = double( n.z ), length = std::sqrt( x*x+y*y+z*z );
    out[0] = float( x / length ); out[1] = float( y / length ); out[2] = float( z / length );
}
void UV( const float p[3], V3 outward, float uv[2] ) {
    const int64_t x = Abs64( outward.x ), y = Abs64( outward.y ), z = Abs64( outward.z );
    if ( z >= x && z >= y ) { uv[0] = p[0]; uv[1] = -p[1]; }
    else if ( x >= y ) { uv[0] = p[1]; uv[1] = -p[2]; }
    else { uv[0] = p[0]; uv[1] = -p[2]; }
}
float Float( Rat a ) { return float( double( a.p ) / double( a.q ) ); }
void EmitCaps( const EditSet& s, const Context& c, uint16_t tile, std::vector<MeshTri>* out ) {
    std::vector<V3> normals; CapNormals( c, &normals );
    for ( size_t ci = 0; ci < c.caps.size(); ++ci ) {
        const Cap& cap = c.caps[ci]; if ( cap.tile != tile ) { continue; }
        MeshTri tri{}; tri.tileId = s.tiles[tile]->tileId; tri.spanId = cap.span->id; tri.role = cap.role; tri.mat = cap.span->mat[cap.role];
        for ( unsigned v = 0; v < 3; ++v ) {
            const unsigned k = cap.role && v ? 3-v : v;
            tri.p[v][0] = float( cap.p[k].x ); tri.p[v][1] = float( cap.p[k].y ); tri.p[v][2] = float( cap.p[k].z );
            Unit( normals[ci*3+k], tri.n[v] ); UV( tri.p[v], cap.normal, tri.uv[v] );
            tri.rgba[v][0] = 255; tri.rgba[v][1] = 255; tri.rgba[v][2] = 255; tri.rgba[v][3] = cap.sample[k]->blend;
        }
        out->push_back( tri );
    }
}
void EmitSide( const EditSet& s, const Edge& left, const Edge& owner, const EdgePiece& piece, const ESpan& span, bool reverse, std::vector<MeshTri>* out ) {
    const int32_t dx = left.bx-left.ax, dy = left.by-left.ay; V3 normal{ dy, -int64_t( dx ), 0 }; if ( reverse ) { normal = Negate( normal ); }
    for ( unsigned j = 1; j + 1 < piece.nv; ++j ) {
        const unsigned index[3] = { 0, reverse ? j+1 : j, reverse ? j : j+1 };
        MeshTri tri{}; tri.tileId = s.tiles[owner.tile]->tileId; tri.spanId = span.id; tri.role = uint8_t( owner.k+2 ); tri.mat = span.mat[2];
        for ( unsigned v = 0; v < 3; ++v ) {
            const unsigned k = index[v];
            tri.p[v][0] = Float( AddRat( { left.ax, 1 }, MulRat( { dx, 1 }, piece.t[k] ) ) );
            tri.p[v][1] = Float( AddRat( { left.ay, 1 }, MulRat( { dy, 1 }, piece.t[k] ) ) ); tri.p[v][2] = Float( piece.z[k] );
            Unit( normal, tri.n[v] ); UV( tri.p[v], normal, tri.uv[v] );
            for ( unsigned color = 0; color < 4; ++color ) { tri.rgba[v][color] = 255; }
        }
        out->push_back( tri );
    }
}

// A gap is (-infinity,bottom_0), (top_(g-1),bottom_g), or (top_last,+infinity).
// Its intersection with another gap exists precisely when every finite lower
// boundary is below every finite upper boundary. Each inequality is affine;
// split at its zero and at d(t)=+/- each height threshold, then classify the
// interval interior exactly. Sky has a floor; gap zero never has one.
struct Line { int64_t a, b; bool finite; };
Line Floor( const Traces& t, size_t gap ) { return gap ? Line{ t.trace[gap-1].z[2], t.trace[gap-1].z[3], true } : Line{ 0, 0, false }; }
Line Ceiling( const Traces& t, size_t gap ) { return gap < t.trace.size() ? Line{ t.trace[gap].z[0], t.trace[gap].z[1], true } : Line{ 0, 0, false }; }
int64_t EvalNumerator( Line line, Rat t ) { return line.a*t.q+( line.b-line.a )*t.p; }
void Crossing( int64_t a, int64_t b, std::vector<Rat>* points ) {
    if ( ( a < 0 && b > 0 ) || ( a > 0 && b < 0 ) ) { points->push_back( MakeRat( a, a-b ) ); }
}
void EmitBands( uint16_t tile, uint32_t edge, const Traces& left, const Traces& right, uint32_t step, uint32_t barrier, uint32_t fall, std::vector<Band>* out ) {
    for ( size_t gl = 0; gl <= left.trace.size(); ++gl ) { for ( size_t gr = 0; gr <= right.trace.size(); ++gr ) {
        const Line floors[2] = { Floor( left, gl ), Floor( right, gr ) }, ceilings[2] = { Ceiling( left, gl ), Ceiling( right, gr ) };
        std::vector<Rat> points{ { 0, 1 }, { 1, 1 } };
        for ( const Line f : floors ) { for ( const Line c : ceilings ) {
            if ( f.finite && c.finite ) { Crossing( f.a-c.a, f.b-c.b, &points ); }
        } }
        const bool both = floors[0].finite && floors[1].finite;
        if ( both ) {
            const int64_t a = floors[0].a-floors[1].a, b = floors[0].b-floors[1].b;
            const uint32_t thresholds[3] = { step, barrier, fall };
            for ( uint32_t threshold : thresholds ) {
                Crossing( a-int64_t( threshold ), b-int64_t( threshold ), &points );
                Crossing( a+int64_t( threshold ), b+int64_t( threshold ), &points );
            }
        }
        std::sort( points.begin(), points.end(), []( Rat a, Rat b ) { return CompareRat( a, b ) < 0; } );
        points.erase( std::unique( points.begin(), points.end(), []( Rat a, Rat b ) { return CompareRat( a, b ) == 0; } ), points.end() );
        const size_t first = out->size();
        for ( size_t i = 0; i+1 < points.size(); ++i ) {
            const Rat mid = MulRat( AddRat( points[i], points[i+1] ), { 1, 2 } ); bool open = true;
            for ( const Line f : floors ) { for ( const Line c : ceilings ) {
                if ( f.finite && c.finite && EvalNumerator( f, mid ) >= EvalNumerator( c, mid ) ) { open = false; }
            } }
            if ( !open ) { continue; } uint8_t kind = NONE;
            if ( both ) {
                const Rat h = MakeRat( Abs64( EvalNumerator( floors[0], mid )-EvalNumerator( floors[1], mid ) ), mid.q );
                kind = CompareRat( h, { step, 1 } ) < 0 ? WALK : CompareRat( h, { barrier, 1 } ) < 0 ? TWOWAY :
                    CompareRat( h, { fall, 1 } ) < 0 ? ONEWAY_DOWN : NONE;
            }
            if ( out->size() > first && out->back().kind == kind && CompareRat( out->back().t1, points[i] ) == 0 ) { out->back().t1 = points[i+1]; }
            else { out->push_back( { tile, edge, points[i], points[i+1], kind } ); }
        }
    } }
}
} // namespace preview_detail

exact::Status BuildPreview( const EditSet& s, uint16_t tile, std::vector<MeshTri>* tris, std::vector<EdgePiece>* apertures ) {
    using namespace preview_detail;
    if ( !tris || !apertures || tile >= s.tiles.size() ) { return exact::BADINPUT; }
    Context context; if ( !Validate( s, &context ) ) { return exact::BADINPUT; }
    MakeEdges( s, &context ); MakeCaps( s, &context ); std::vector<MeshTri> mesh; std::vector<EdgePiece> air; EmitCaps( s, context, tile, &mesh );
    for ( size_t i = 0; i < context.edges.size(); ) {
        size_t end = i+1; while ( end < context.edges.size() && SameEdge( context.edges[i], context.edges[end] ) ) { ++end; }
        if ( end-i > 2 ) { return exact::BADINPUT; } const Edge& left = context.edges[i]; const Edge* right = end-i == 2 ? &context.edges[i+1] : nullptr;
        if ( right && ( left.ax != right->bx || left.ay != right->by || left.bx != right->ax || left.by != right->ay ) ) { return exact::BADINPUT; }
        if ( left.tile == tile || ( right && right->tile == tile ) ) {
            Traces l, r; MakeTraces( s, context, &left, false, &l ); MakeTraces( s, context, right, true, &r );
            const uint32_t needed = SweepEdge( l.View(), r.View(), nullptr, 0 ); if ( needed == UINT32_MAX ) { return exact::BADINPUT; }
            std::vector<EdgePiece> pieces( needed );
            if ( SweepEdge( l.View(), r.View(), pieces.data(), needed ) != needed ) { return exact::BADINPUT; }
            for ( const EdgePiece& piece : pieces ) {
                if ( piece.kind == APERTURE ) { if ( left.tile == tile ) { air.push_back( piece ); } }
                else if ( piece.kind == EXPOSED_L && left.tile == tile ) {
                    const ESpan* span = SpanById( s, left, piece.spanL ); if ( !span ) { return exact::BADINPUT; } EmitSide( s, left, left, piece, *span, false, &mesh );
                } else if ( piece.kind == EXPOSED_R && right && right->tile == tile ) {
                    const ESpan* span = SpanById( s, *right, piece.spanR ); if ( !span ) { return exact::BADINPUT; } EmitSide( s, left, *right, piece, *span, true, &mesh );
                }
            }
        }
        i = end;
    }
    tris->swap( mesh ); apertures->swap( air ); return exact::OK;
}

bool PreviewTileValid( const ETile& tile ) {
    EditSet s; s.tiles.push_back( const_cast<ETile*>( &tile ) );
    preview_detail::Context context; return preview_detail::Validate( s, &context );
}

void Bands( const EditSet& s, uint16_t tile, uint32_t maxStep, uint32_t maxBarrier, uint32_t maxFall, std::vector<Band>* out ) {
    using namespace preview_detail;
    if ( !out ) { return; } out->clear(); if ( tile >= s.tiles.size() || maxStep > maxBarrier || maxBarrier > maxFall ) { return; }
    Context context; if ( !Validate( s, &context ) ) { return; } MakeEdges( s, &context );
    for ( size_t i = 0; i < context.edges.size(); ) {
        size_t end = i+1; while ( end < context.edges.size() && SameEdge( context.edges[i], context.edges[end] ) ) { ++end; }
        if ( end-i > 2 ) { out->clear(); return; } const Edge& left = context.edges[i]; const Edge* right = end-i == 2 ? &context.edges[i+1] : nullptr;
        if ( left.tile == tile ) {
            Traces l, r; MakeTraces( s, context, &left, false, &l ); MakeTraces( s, context, right, true, &r );
            EmitBands( tile, left.tri*3u+left.k, l, r, maxStep, maxBarrier, maxFall, out );
        }
        i = end;
    }
}
} // namespace terrainedit
