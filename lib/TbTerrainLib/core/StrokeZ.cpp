#include "TerrainEdit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace terrainedit {
namespace {
namespace et = exact::terrain;

KDiag Diag( uint32_t code, int32_t a = 0 ) {
    return KDiag{ code, UINT16_MAX, UINT32_MAX, UINT8_MAX, 0, 0, a, 0 };
}
KOut Refuse( uint32_t code, int32_t a = 0 ) { return KOut{ REFUSED, { Diag( code, a ) }, 0 }; }
int32_t Payload( int64_t x ) { return int32_t( std::clamp<int64_t>( x, INT32_MIN, INT32_MAX ) ); }
int64_t FloorDiv( int64_t x, int64_t q ) { return x / q - ( x % q < 0 ); }
uint64_t Distance( int64_t a, int64_t b ) {
    return a >= b ? uint64_t( a ) - uint64_t( b ) : uint64_t( b ) - uint64_t( a );
}
uint64_t ISqrt( uint64_t x ) {
    uint64_t r = 0, bit = uint64_t( 1 ) << 62;
    while ( bit > x ) { bit >>= 2; }
    while ( bit ) {
        if ( x >= r + bit ) { x -= r + bit; r = ( r >> 1 ) + bit; }
        else { r >>= 1; }
        bit >>= 2;
    }
    return r;
}
bool GoodDab( const Dab& d ) { return d.radius >= 1 && d.radius <= 65536 && d.falloff <= FALLOFF_LINEAR; }
const ESample& Sample( const ETile& t, uint32_t id ) {
    uint32_t v = 0, p = 0;
    if ( !FindSample( t, id, &v, &p ) ) { std::terminate(); }
    return t.vert[v][p];
}
ESample& Sample( ETile& t, uint32_t id ) {
    uint32_t v = 0, p = 0;
    if ( !FindSample( t, id, &v, &p ) ) { std::terminate(); }
    return t.vert[v][p];
}
// Review m2: per-tile id indices for the hot paths, built once per kernel call (valid while vert lists keep their layout;
// a Copy of the set has the same layout until GC).
struct Indices {
    std::vector<SampleIndex> x;
    explicit Indices( const EditSet& s ) : x( s.tiles.size() ) { for ( size_t i = 0; i < s.tiles.size(); ++i ) { BuildSampleIndex( *s.tiles[i], &x[i] ); } }
    template<class Tile> auto& At( Tile& t, uint16_t tile, uint32_t id ) const {
        uint32_t v = 0, p = 0;
        if ( tile >= x.size() || !FindSample( x[tile], id, &v, &p ) ) { std::terminate(); }
        return t.vert[v][p];
    }
};
void GC( ETile& t ) {
    // the referenced sample ids as a sorted array (round 1b: a std::set a changed tile cost about 0.4 ms)
    std::vector<uint32_t> used;
    for ( const auto& list : t.tri ) { for ( const ESpan& p : list ) { used.insert( used.end(), p.smp, p.smp + 6 ); } }
    std::sort( used.begin(), used.end() ); used.erase( std::unique( used.begin(), used.end() ), used.end() );
    for ( auto& list : t.vert ) {
        list.erase( std::remove_if( list.begin(), list.end(), [&]( const ESample& a ) {
            return !std::binary_search( used.begin(), used.end(), a.id ); } ), list.end() );
        std::sort( list.begin(), list.end(), []( const ESample& a, const ESample& b ) { return std::tie( a.z, a.id ) < std::tie( b.z, b.id ); } );
    }
}
struct Copy {
    std::vector<ETile> tiles;
    EditSet set;
    explicit Copy( const EditSet& s ) : set{ {} } {
        tiles.reserve( s.tiles.size() );
        for ( const ETile* t : s.tiles ) { tiles.push_back( *t ); }
        for ( ETile& t : tiles ) { set.tiles.push_back( &t ); }
    }
    void Commit( EditSet& s, const std::vector<bool>& changed ) {
        for ( size_t i = 0; i < tiles.size(); ++i ) { if ( changed[i] ) { *s.tiles[i] = std::move( tiles[i] ); } }
    }
};
std::vector<et::Diag> Validate( const EditSet& s ) {
    std::vector<et::Diag> d;
    if ( ValidateSet( s, &d ) == UINT32_MAX ) { std::terminate(); }
    return d;
}
std::vector<et::Diag> Fresh( const std::vector<et::Diag>& before, const EditSet& s ) {
    std::vector<et::Diag> d; NewDiags( before, Validate( s ), &d ); return d;
}
// ClassOfSample with the tiles' slot offsets summed once (review F6, round 1b): ClassOfSample walks every earlier tile on
// each call, which made ZApply's span loops quadratic in the EditSet. Same result for every argument.
struct ClassSlots {
    std::vector<size_t> offset; std::vector<bool> valid;
    ClassSlots( const EditSet& s ) : offset( s.tiles.size(), 0 ), valid( s.tiles.size(), false ) {
        size_t slot = 0; bool ok = true;
        for ( size_t i = 0; i < s.tiles.size(); ++i ) {
            valid[i] = ok && s.tiles[i] != nullptr; offset[i] = slot;
            if ( !s.tiles[i] || s.tiles[i]->nextSampleId > std::numeric_limits<size_t>::max() - slot ) { ok = false; continue; }
            slot += s.tiles[i]->nextSampleId;
        }
    }
    uint32_t operator()( const EditSet& s, const Classes& c, uint16_t tile, uint32_t sampleId ) const {
        if ( tile >= s.tiles.size() || !s.tiles[tile] || sampleId >= s.tiles[tile]->nextSampleId || !valid[tile] ) { return NO_CLASS; }
        if ( offset[tile] > std::numeric_limits<size_t>::max() - sampleId ) { return NO_CLASS; }
        const size_t slot = offset[tile] + sampleId;
        return slot < c.classOf.size() ? c.classOf[slot] : NO_CLASS;
    }
};
struct ClassData {
    int64_t z, x16, y16;
    bool fixed;
};
std::vector<ClassData> Data( const EditSet& s, const Classes& c ) {
    std::vector<ClassData> out; const Indices idx( s );
    out.reserve( NumClasses( c ) );
    for ( uint32_t k = 0; k < NumClasses( c ); ++k ) {
        const SRef r = c.members[c.first[k]]; const ETile& t = *s.tiles[r.tile];
        const ESample& a = idx.At( t, r.tile, r.sampleId );
        ClassData d{ int64_t( t.origin[2] ) + a.z, 16 * ( int64_t( t.origin[0] ) + a.x ),
                     16 * ( int64_t( t.origin[1] ) + a.y ), false };
        for ( uint32_t j = c.first[k]; j < c.first[k + 1]; ++j ) {
            const SRef q = c.members[j]; d.fixed = d.fixed || ( idx.At( *s.tiles[q.tile], q.tile, q.sampleId ).flags & et::SAMPLE_PINNED );
        }
        out.push_back( d );
    }
    return out;
}
KDiag ClassDiag( const Classes& c, uint32_t k, uint32_t code, int64_t a, int64_t b ) {
    KDiag d = Diag( code ); const SRef r = c.members[c.first[k]];
    d.tile = r.tile; d.sampleId = r.sampleId; d.a = Payload( a ); d.b = Payload( b ); return d;
}
KDiag SpanDiag( uint16_t tile, uint32_t tri, uint32_t span, uint32_t code ) {
    KDiag d = Diag( code ); d.tile = tile; d.column = tri / 2; d.tri = uint8_t( tri % 2 ); d.spanId = span; return d;
}
// SheetNeighbours with the spans that use a sample in the role found through a per-tile index built on first use and
// ClassSlots (round 1b): SheetNeighbours scans every span of a member's tile and walks the earlier tiles for each class it
// meets, which made the sheet's walk cost the tiles' size times the classes under the dab. The same sorted, unique result.
struct SheetIndex {
    const EditSet& s; const Classes& c; const ClassSlots slots; const uint32_t role;
    std::vector<std::vector<std::vector<const ESpan*>>> uses; // tile, sample id: the spans using it in the role
    SheetIndex( const EditSet& set, const Classes& classes, bool bottom )
        : s( set ), c( classes ), slots( set ), role( bottom ? 0u : 3u ), uses( set.tiles.size() ) {}
    void Neighbours( uint32_t cls, std::vector<uint32_t>* out ) {
        std::vector<uint32_t> result;
        if ( cls < NumClasses( c ) ) {
            for ( uint32_t i = c.first[cls]; i < c.first[cls + 1]; ++i ) {
                const SRef& ref = c.members[i];
                if ( ref.tile >= s.tiles.size() ) { continue; }
                auto& byId = uses[ref.tile];
                if ( byId.empty() ) {
                    byId.resize( size_t( s.tiles[ref.tile]->nextSampleId ) + 1 );
                    for ( const auto& list : s.tiles[ref.tile]->tri ) { for ( const ESpan& span : list ) {
                        for ( uint32_t k = 0; k < 3; ++k ) {
                            const uint32_t id = span.smp[role + k];
                            // a span names a sample once per vertex; record it once per sample
                            if ( id < byId.size() && ( byId[id].empty() || byId[id].back() != &span ) ) { byId[id].push_back( &span ); }
                        }
                    } }
                }
                if ( ref.sampleId >= byId.size() ) { continue; }
                for ( const ESpan* span : byId[ref.sampleId] ) {
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const uint32_t other = slots( s, c, ref.tile, span->smp[role + k] );
                        if ( other != NO_CLASS && other != cls ) { result.push_back( other ); }
                    }
                }
            }
        }
        std::sort( result.begin(), result.end() ); result.erase( std::unique( result.begin(), result.end() ), result.end() );
        *out = std::move( result );
    }
};
bool Sheet( const EditSet& s, const Classes& c, const std::vector<ClassData>& data,
            const Pick& p, const Dab& d, std::vector<uint32_t>* out ) {
    uint32_t tri = 0, pos = 0;
    if ( p.tile >= s.tiles.size() || p.bottom > 1 || !FindSpan( *s.tiles[p.tile], p.spanId, &tri, &pos ) ) { return false; }
    const ESpan& span = s.tiles[p.tile]->tri[tri][pos];
    std::vector<bool> seen( NumClasses( c ), false ); std::vector<uint32_t> queue;
    for ( uint32_t v = 0; v < 3; ++v ) {
        const uint32_t k = ClassOfSample( s, c, p.tile, span.smp[( p.bottom ? 0 : 3 ) + v] );
        if ( k == NO_CLASS ) { return false; }
        if ( !seen[k] ) { seen[k] = true; queue.push_back( k ); }
    }
    SheetIndex index( s, c, p.bottom != 0 );
    for ( size_t at = 0; at < queue.size(); ++at ) {
        std::vector<uint32_t> adj; index.Neighbours( queue[at], &adj );
        for ( uint32_t k : adj ) { if ( !seen[k] && DabWeight( d, data[k].x16, data[k].y16 ) ) { seen[k] = true; queue.push_back( k ); } }
    }
    *out = std::move( queue ); return true;
}
int64_t Weighted( int32_t a, uint32_t w ) {
    const int64_t magnitude = a < 0 ? -int64_t( a ) : a;
    const int64_t delta = ( magnitude * w + 32768 ) >> 16;
    return a < 0 ? -delta : delta;
}
bool InRange( const ETile& t, int64_t z ) {
    return z > -( int64_t( 1 ) << 18 ) && z < ( int64_t( 1 ) << 18 ) &&
           z - int64_t( t.origin[2] ) >= INT16_MIN && z - int64_t( t.origin[2] ) <= INT16_MAX;
}
uint32_t GeneratedChanges( const ETile& before, const ETile& after ) {
    // A newly default-constructed output has empty vectors but need not have
    // initialized scalar metadata; generation never reads those empty-record fields.
    if ( before.diag.empty() && before.tri.empty() && before.vert.empty() ) {
        uint32_t count = uint32_t( after.diag.size() );
        for ( const auto& list : after.tri ) { count += uint32_t( list.size() ); }
        for ( const auto& list : after.vert ) { count += uint32_t( list.size() ); }
        return count;
    }
    const bool frame = before.tileId != after.tileId || before.step != after.step || before.N != after.N ||
        !std::equal( before.origin, before.origin + 3, after.origin );
    std::map<uint32_t, const ESample*> samples;
    std::map<uint32_t, const ESpan*> spans;
    for ( const auto& list : before.vert ) { for ( const ESample& a : list ) { samples.emplace( a.id, &a ); } }
    for ( const auto& list : before.tri ) { for ( const ESpan& a : list ) { spans.emplace( a.id, &a ); } }
    uint32_t count = 0;
    for ( const auto& list : after.vert ) { for ( const ESample& a : list ) {
        const auto found = samples.find( a.id ); bool changed = frame || found == samples.end();
        if ( found != samples.end() ) {
            const ESample& b = *found->second;
            changed = changed || std::tie( a.gen, a.x, a.y, a.z, a.blend, a.flags ) != std::tie( b.gen, b.x, b.y, b.z, b.blend, b.flags );
            samples.erase( found );
        }
        if ( changed ) { ++count; }
    } }
    for ( const auto& list : after.tri ) { for ( const ESpan& a : list ) {
        const auto found = spans.find( a.id ); bool changed = frame || found == spans.end();
        if ( found != spans.end() ) {
            const ESpan& b = *found->second;
            changed = changed || std::tie( a.gen, a.flags, a.lotag, a.hitag ) != std::tie( b.gen, b.flags, b.lotag, b.hitag ) ||
                !std::equal( a.smp, a.smp + 6, b.smp );
            for ( uint32_t k = 0; k < 3; ++k ) {
                changed = changed || a.mat[k] != b.mat[k] || a.mat[k] >= after.mats.size() || b.mat[k] >= before.mats.size() ||
                    after.mats[a.mat[k]] != before.mats[b.mat[k]];
            }
            spans.erase( found );
        }
        if ( changed ) { ++count; }
    } }
    count += uint32_t( samples.size() + spans.size() );
    const size_t columns = std::max( before.diag.size(), after.diag.size() );
    for ( size_t i = 0; i < columns; ++i ) {
        bool changed = frame || i >= before.diag.size() || i >= after.diag.size() ||
            i >= before.colFlags.size() || i >= before.colGen.size() || i * 2 + 1 >= before.tri.size();
        if ( !changed ) {
            changed = before.diag[i] != after.diag[i] || before.colFlags[i] != after.colFlags[i] || before.colGen[i] != after.colGen[i] ||
                before.tri[i * 2].size() != after.tri[i * 2].size() || before.tri[i * 2 + 1].size() != after.tri[i * 2 + 1].size();
        }
        if ( changed ) { ++count; }
    }
    return count;
}
uint32_t Hash32( int x, int y, int seed, uint32_t salt ) {
    uint32_t h = uint32_t( seed ) ^ salt;
    h ^= uint32_t( x ) + 0x9e3779b9u + ( h << 6u ) + ( h >> 2u );
    h ^= uint32_t( y ) + 0x85ebca6bu + ( h << 6u ) + ( h >> 2u );
    h ^= h >> 16u; h *= 0x7feb352du; h ^= h >> 15u; h *= 0x846ca68bu; h ^= h >> 16u; return h;
}
double Hash01( int x, int y, int seed, uint32_t salt ) { return double( Hash32( x, y, seed, salt ) & 0x00FFFFFFu ) / double( 0x01000000u ); }
// RB TerrainGeneratorDialog.cpp:151-204; sqrt(dx*dx+dy*dy) deliberately replaces hypot.
double Voronoi( double u, double v, const GenParams& g ) {
    const double x = u * g.frequency, y = v * g.frequency;
    const int cellX = int( std::floor( x ) ), cellY = int( std::floor( y ) );
    double nearest = std::numeric_limits<double>::max(), second = nearest;
    for ( int dy = -1; dy <= 1; ++dy ) { for ( int dx = -1; dx <= 1; ++dx ) {
        const int cx = cellX + dx, cy = cellY + dy;
        const double featureX = double( cx ) + Hash01( cx, cy, g.seed, 0x1234u );
        const double featureY = double( cy ) + Hash01( cx, cy, g.seed, 0x9abcu );
        const double ex = x - featureX, ey = y - featureY;
        const double distance = std::sqrt( ex * ex + ey * ey );
        if ( distance < nearest ) { second = nearest; nearest = distance; }
        else if ( distance < second ) { second = distance; }
    } }
    const double peak = 1.0 - std::clamp( nearest / std::sqrt( 2.0 ), 0.0, 1.0 );
    const double ridge = std::clamp( ( second - nearest ) * 1.35, 0.0, 1.0 );
    const double roughness = std::clamp( g.roughness, 0.0, 2.0 ) / 2.0;
    return std::clamp( peak * ( 1.0 - roughness ) + ridge * roughness, 0.0, 1.0 );
}
} // namespace

uint32_t DabWeight( const Dab& d, int64_t x16, int64_t y16 ) {
    if ( !GoodDab( d ) ) { return 0; }
    const uint64_t r = uint64_t( d.radius ) * 16, dx = Distance( x16, d.cx16 ), dy = Distance( y16, d.cy16 );
    // Bound before subtraction/squaring: arbitrary int64 centres are safe.
    if ( dx >= r || dy >= r ) { return 0; }
    const uint64_t d2 = dx * dx + dy * dy, r2 = r * r;
    if ( d2 >= r2 ) { return 0; }
    const uint64_t u = d2 * 65536 / r2, v = 65536 - u;
    if ( d.falloff == FALLOFF_FLAT ) { return 65536; }
    if ( d.falloff == FALLOFF_LINEAR ) { return uint32_t( 65536 - ISqrt( u * 65536 ) ); }
    return uint32_t( v * v >> 16 );
}

KOut ZApply( EditSet& s, const Classes& c, const std::vector<int64_t>& proposedZ, bool strict ) {
    try {
        const uint32_t count = NumClasses( c );
        if ( proposedZ.size() != count ) { return Refuse( et::DIAG_RANGE ); }
        const auto data = Data( s, c ); const Indices idx( s ); const ClassSlots slots( s );
        std::vector<bool> restored( count, false ); std::vector<KDiag> restoreDiags, clampDiags;
        // Review m2: the strict form must refuse at its first clamp or restore, so it stops there instead of iterating.
        const auto refuseNow = [&]() {
            std::vector<KDiag> diags = restoreDiags; diags.insert( diags.end(), clampDiags.begin(), clampDiags.end() );
            return KOut{ REFUSED, std::move( diags ), 0 };
        };
        std::vector<std::vector<uint32_t>> lower( count ), upper( count );
        const auto cls = [&]( uint16_t ti, uint32_t id ) { return slots( s, c, ti, id ); };
        const auto edge = [&]( uint16_t ti, uint32_t lo, uint32_t hi ) {
            if ( lo == hi ) { return; }
            const uint32_t a = cls( ti, lo ), b = cls( ti, hi );
            if ( a == NO_CLASS || b == NO_CLASS ) { std::terminate(); }
            lower[b].push_back( a ); upper[a].push_back( b );
        };
        for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
            for ( const auto& list : s.tiles[ti]->tri ) { for ( size_t j = 0; j < list.size(); ++j ) {
                for ( uint32_t v = 0; v < 3; ++v ) {
                    edge( uint16_t( ti ), list[j].smp[v], list[j].smp[v + 3] );
                    if ( j + 1 < list.size() ) { edge( uint16_t( ti ), list[j].smp[v + 3], list[j + 1].smp[v] ); }
                }
            } }
        }
        std::vector<uint32_t> order( count );
        for ( uint32_t k = 0; k < count; ++k ) {
            order[k] = k;
            if ( data[k].fixed && proposedZ[k] != data[k].z ) {
                restored[k] = true; restoreDiags.push_back( ClassDiag( c, k, K_PINNED, proposedZ[k], data[k].z ) );
            }
        }
        std::sort( order.begin(), order.end(), [&]( uint32_t a, uint32_t b ) { return std::tie( data[a].z, a ) < std::tie( data[b].z, b ); } );
        std::vector<int64_t> z( count );
        for ( ;; ) {
            clampDiags.clear();
            for ( uint32_t k = 0; k < count; ++k ) { z[k] = restored[k] ? data[k].z : proposedZ[k]; }
            for ( uint32_t k : order ) { if ( z[k] < data[k].z ) {
                int64_t bound = INT64_MIN;
                for ( uint32_t a : lower[k] ) {
                    const int64_t q = z[a] > data[a].z ? data[a].z : z[a];
                    bound = std::max( bound, q == INT64_MAX ? q : q + 1 );
                }
                // Never push a down-mover above its original position, even on an input carrying issues.
                if ( z[k] < bound ) {
                    z[k] = std::min( data[k].z, bound );
                    clampDiags.push_back( ClassDiag( c, k, proposedZ[k] == bound - ( bound != INT64_MIN ) ? et::DIAG_PINCH : et::DIAG_ORDER, proposedZ[k], z[k] ) );
                }
            } }
            for ( auto it = order.rbegin(); it != order.rend(); ++it ) {
                const uint32_t k = *it;
                if ( z[k] <= data[k].z ) { continue; }
                int64_t bound = INT64_MAX;
                for ( uint32_t b : upper[k] ) { bound = std::min( bound, z[b] == INT64_MIN ? z[b] : z[b] - 1 ); }
                if ( z[k] > bound ) {
                    z[k] = std::max( data[k].z, bound );
                    clampDiags.push_back( ClassDiag( c, k, proposedZ[k] == bound + ( bound != INT64_MAX ) ? et::DIAG_PINCH : et::DIAG_ORDER, proposedZ[k], z[k] ) );
                }
            }
            if ( strict && ( !clampDiags.empty() || !restoreDiags.empty() ) ) { return refuseNow(); }
            bool again = false;
            const auto restore = [&]( const std::vector<uint32_t>& involved, const KDiag& d ) {
                bool any = false;
                for ( uint32_t k : involved ) {
                    if ( !restored[k] && z[k] != data[k].z ) { restored[k] = true; any = true; }
                }
                if ( any ) { restoreDiags.push_back( d ); again = true; }
                return any;
            };
            for ( uint32_t k = 0; k < count; ++k ) {
                if ( z[k] == data[k].z ) { continue; }
                bool range = false;
                for ( uint32_t m = c.first[k]; m < c.first[k + 1]; ++m ) { range = range || !InRange( *s.tiles[c.members[m].tile], z[k] ); }
                if ( range ) { restore( { k }, ClassDiag( c, k, et::DIAG_RANGE, proposedZ[k], data[k].z ) ); break; }
            }
            if ( again ) { if ( strict ) { return refuseNow(); } continue; }
            std::vector<bool> pendingRestore( count, false ); std::vector<KDiag> pendingDiags;
            const auto localRestore = [&]( const std::vector<uint32_t>& involved, const KDiag& d ) {
                bool any = false;
                for ( uint32_t k : involved ) {
                    if ( !restored[k] && !pendingRestore[k] && z[k] != data[k].z ) { pendingRestore[k] = true; any = true; }
                }
                if ( any ) { pendingDiags.push_back( d ); }
            };
            // Diagnose a single immutable candidate snapshot. Restore the union of its
            // violations together: doing one triangle first would make its restored corner
            // rescue adjacent thin wedges, contrary to the whole-slab refusal contract.
            // z itself is unchanged throughout this pass. The next candidate is made only
            // after recomputing every clamp with the complete restored set.
            for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
                const ETile& tile = *s.tiles[ti];
                for ( uint32_t tr = 0; tr < tile.tri.size(); ++tr ) {
                    const auto& list = tile.tri[tr];
                    for ( size_t j = 0; j < list.size(); ++j ) {
                        const ESpan& span = list[j]; std::vector<uint32_t> ids;
                        for ( uint32_t id : span.smp ) { ids.push_back( cls( uint16_t( ti ), id ) ); }
                        int64_t thickness[3], sum = 0, maximum = INT64_MIN;
                        for ( uint32_t v = 0; v < 3; ++v ) {
                            const int64_t b = z[ids[v]], t = z[ids[v + 3]];
                            thickness[v] = t - b; sum += thickness[v]; maximum = std::max( maximum, thickness[v] );
                            if ( b > t || ( b == t && span.smp[v] != span.smp[v + 3] ) ) {
                                localRestore( ids, SpanDiag( uint16_t( ti ), tr, span.id, b > t ? et::DIAG_ORDER : et::DIAG_PINCH ) );
                            }
                        }
                        const ESample& a = idx.At( tile, uint16_t( ti ), span.smp[0] ); const ESample& b = idx.At( tile, uint16_t( ti ), span.smp[1] );
                        const ESample& d = idx.At( tile, uint16_t( ti ), span.smp[2] );
                        const int64_t det = ( int64_t( b.x ) - a.x ) * ( int64_t( d.y ) - a.y ) - ( int64_t( b.y ) - a.y ) * ( int64_t( d.x ) - a.x );
                        // XY int16 gives |det|<2^33; all z now fit their old int32 origin plus int16.
                        // Avoid an overflowing product for malformed input: only a tiny positive sum can violate volume.
                        const bool thinVolume = det <= 0 || sum <= 0 || ( det < 6 && sum < 6 && det * sum < 6 );
                        if ( maximum < 4 || thinVolume ) { localRestore( ids, SpanDiag( uint16_t( ti ), tr, span.id, et::DIAG_THIN ) ); }
                        if ( j + 1 < list.size() ) {
                            const ESpan& next = list[j + 1]; auto pair = ids; bool separated = false;
                            for ( uint32_t id : next.smp ) { pair.push_back( cls( uint16_t( ti ), id ) ); }
                            for ( uint32_t v = 0; v < 3; ++v ) {
                                const int64_t top = z[ids[v + 3]], bot = z[pair[v + 6]];
                                separated = separated || bot > top;
                                if ( top > bot || ( top == bot && span.smp[v + 3] != next.smp[v] ) ) {
                                    localRestore( pair, SpanDiag( uint16_t( ti ), tr, next.id, top > bot ? et::DIAG_ORDER : et::DIAG_PINCH ) );
                                }
                            }
                            if ( !separated ) { localRestore( pair, SpanDiag( uint16_t( ti ), tr, next.id, et::DIAG_MERGE ) ); }
                        }
                    }
                }
            }
            if ( !pendingDiags.empty() ) {
                for ( uint32_t k = 0; k < count; ++k ) { restored[k] = restored[k] || pendingRestore[k]; }
                restoreDiags.insert( restoreDiags.end(), pendingDiags.begin(), pendingDiags.end() );
                if ( strict ) { return refuseNow(); }
                continue; // The single restoration batch is followed immediately by reclamping.
            }
            Copy copy( s ); std::vector<bool> changedTiles( s.tiles.size(), false ); uint32_t changed = 0;
            for ( uint32_t k = 0; k < count; ++k ) { if ( z[k] != data[k].z ) {
                for ( uint32_t m = c.first[k]; m < c.first[k + 1]; ++m ) {
                    const SRef r = c.members[m]; ETile& t = copy.tiles[r.tile];
                    idx.At( t, r.tile, r.sampleId ).z = int16_t( z[k] - t.origin[2] ); changedTiles[r.tile] = true; ++changed;
                }
            } }
            for ( size_t ti = 0; ti < copy.tiles.size(); ++ti ) { if ( changedTiles[ti] ) { GC( copy.tiles[ti] ); } }
            // review F6 (round 1b): ValidateSet on the changed tiles and their rings only, before and after on the same
            // subset (FreshDiags); equal to the whole set's NewDiags, so the same restores and refusals follow
            std::vector<et::Diag> fresh;
            if ( FreshDiags( s, copy.set, changedTiles, &fresh ) == UINT32_MAX ) { std::terminate(); }
            for ( const et::Diag& d : fresh ) {
                const KDiag kd = FromDiag( copy.set, d ); std::vector<uint32_t> involved;
                if ( kd.tile < s.tiles.size() ) {
                    uint32_t tr = 0, pos = 0;
                    if ( kd.spanId && FindSpan( *s.tiles[kd.tile], kd.spanId, &tr, &pos ) ) {
                        for ( uint32_t id : s.tiles[kd.tile]->tri[tr][pos].smp ) { involved.push_back( cls( kd.tile, id ) ); }
                    } else if ( kd.sampleId && cls( kd.tile, kd.sampleId ) != NO_CLASS ) { involved.push_back( cls( kd.tile, kd.sampleId ) ); }
                    else { for ( uint32_t k = 0; k < count; ++k ) { for ( uint32_t m = c.first[k]; m < c.first[k + 1]; ++m ) {
                        if ( c.members[m].tile == kd.tile ) { involved.push_back( k ); break; }
                    } } }
                } else { involved = order; }
                if ( !restore( involved, kd ) ) { restore( order, kd ); }
                if ( again ) { break; }
            }
            if ( again ) { if ( strict ) { return refuseNow(); } continue; }
            // If GC alone exposes a diagnostic there may be no moved class left to restore.
            if ( !fresh.empty() ) { return KOut{ REFUSED, { FromDiag( copy.set, fresh.front() ) }, 0 }; }
            std::vector<KDiag> diags = restoreDiags; diags.insert( diags.end(), clampDiags.begin(), clampDiags.end() );
            if ( !diags.empty() && ( strict || !changed ) ) { return KOut{ REFUSED, std::move( diags ), 0 }; }
            const uint8_t outcome = diags.empty() ? EXACT : APPROXIMATED;
            copy.Commit( s, changedTiles ); return KOut{ outcome, std::move( diags ), changed };
        }
    } catch ( ... ) { std::terminate(); }
}

KOut RaiseLower( EditSet& s, const Pick& p, const Dab& d, int32_t amount ) {
    try {
        if ( !GoodDab( d ) ) { return Refuse( et::DIAG_RANGE, d.radius ); }
        if ( amount < -65535 || amount > 65535 ) { return Refuse( et::DIAG_RANGE, amount ); }
        Classes c; BuildClasses( s, &c ); const auto data = Data( s, c ); std::vector<uint32_t> sheet;
        if ( !Sheet( s, c, data, p, d, &sheet ) ) { return Refuse( et::DIAG_RANGE ); }
        std::vector<int64_t> z; for ( const auto& a : data ) { z.push_back( a.z ); }
        for ( uint32_t k : sheet ) { z[k] += Weighted( amount, DabWeight( d, data[k].x16, data[k].y16 ) ); }
        return ZApply( s, c, z, false );
    } catch ( ... ) { std::terminate(); }
}
KOut Smooth( EditSet& s, const Pick& p, const Dab& d, uint32_t strengthQ16 ) {
    try {
        if ( !GoodDab( d ) ) { return Refuse( et::DIAG_RANGE, d.radius ); }
        if ( strengthQ16 > 65536 ) { return Refuse( et::DIAG_RANGE, Payload( strengthQ16 ) ); }
        Classes c; BuildClasses( s, &c ); const auto data = Data( s, c ); std::vector<uint32_t> sheet;
        if ( !Sheet( s, c, data, p, d, &sheet ) ) { return Refuse( et::DIAG_RANGE ); }
        std::vector<int64_t> z; for ( const auto& a : data ) { z.push_back( a.z ); }
        for ( uint32_t k : sheet ) {
            const uint32_t w = DabWeight( d, data[k].x16, data[k].y16 );
            if ( !w || !strengthQ16 ) { continue; }
            std::vector<uint32_t> neighbours; SheetNeighbours( s, c, k, p.bottom != 0, &neighbours );
            const size_t n = neighbours.size(); if ( !n ) { continue; }
            if ( n > 64 ) { return Refuse( et::DIAG_RANGE, Payload( int64_t( n ) ) ); }
            int64_t delta = 0; for ( uint32_t a : neighbours ) { delta += data[a].z - data[k].z; }
            const int64_t factor = int64_t( w ) * strengthQ16, divisor = int64_t( n ) * ( int64_t( 1 ) << 32 );
            // For valid heights: |delta|<64*2^19, factor<=2^32, hence |2P+D|<2^59.
            // Also bound malformed documents before multiplying, so no arithmetic can overflow.
            const int64_t limit = ( INT64_MAX - divisor ) / 2 / factor;
            if ( delta > limit || delta < -limit ) { return Refuse( et::DIAG_RANGE ); }
            const int64_t product = delta * factor;
            z[k] += FloorDiv( 2 * product + divisor, 2 * divisor );
        }
        return ZApply( s, c, z, false );
    } catch ( ... ) { std::terminate(); }
}
KOut Snap( EditSet& s, int32_t quantum, bool xy, const std::vector<bool>* selectedTiles ) {
    try {
        if ( quantum < 1 || quantum > 64 || ( quantum & ( quantum - 1 ) ) ) { return Refuse( et::DIAG_RANGE, quantum ); }
        if ( selectedTiles && selectedTiles->size() != s.tiles.size() ) { return Refuse( et::DIAG_RANGE, Payload( int64_t( selectedTiles->size() ) ) ); }
        Classes c; BuildClasses( s, &c ); const auto data = Data( s, c ); std::vector<int64_t> z;
        const auto selected = [&]( uint16_t tile ) { return !selectedTiles || ( *selectedTiles )[tile]; };
        for ( uint32_t k = 0; k < data.size(); ++k ) {
            const ClassData& d = data[k]; z.push_back( d.z ); if ( d.fixed ) { continue; }
            // Review m3: snap only classes with a member in a selected tile.
            bool any = false, ring = false;
            for ( uint32_t m = c.first[k]; m < c.first[k + 1]; ++m ) { if ( selected( c.members[m].tile ) ) { any = true; } else { ring = true; } }
            if ( !any ) { continue; }
            if ( xy ) { for ( uint32_t m = c.first[k]; m < c.first[k + 1]; ++m ) {
                const SRef r = c.members[m]; const ETile& t = *s.tiles[r.tile]; const ESample& a = Sample( t, r.sampleId );
                if ( ( int64_t( t.origin[0] ) + a.x ) % quantum || ( int64_t( t.origin[1] ) + a.y ) % quantum ) {
                    return KOut{ REFUSED, { ClassDiag( c, k, et::DIAG_DISPLACE, 0, 0 ) }, 0 };
                }
            } }
            z[k] = quantum * FloorDiv( 2 * d.z + quantum, 2 * int64_t( quantum ) );
            // A snapped class that would also move a member in an unselected (ring) tile is refused (review m3).
            if ( ring && z[k] != d.z ) { return KOut{ REFUSED, { ClassDiag( c, k, K_ADJACENT, z[k], d.z ) }, 0 }; }
        }
        return ZApply( s, c, z, true );
    } catch ( ... ) { std::terminate(); }
}

KOut Paint( EditSet& s, const Pick& p, const Dab& d, uint8_t roleMask, const char* material, int16_t blendDelta ) {
    try {
        if ( !GoodDab( d ) ) { return Refuse( et::DIAG_RANGE, d.radius ); }
        Classes c; BuildClasses( s, &c ); const auto data = Data( s, c ); std::vector<uint32_t> sheet;
        if ( !Sheet( s, c, data, p, d, &sheet ) ) { return Refuse( et::DIAG_RANGE ); }
        const auto baseline = Validate( s ); Copy copy( s ); std::vector<bool> changedTiles( s.tiles.size(), false ); uint32_t changed = 0;
        for ( uint32_t k : sheet ) {
            const int64_t delta = Weighted( blendDelta, DabWeight( d, data[k].x16, data[k].y16 ) );
            // Fable w2 F6 (seam blends): every member takes one value, the first member's blend plus the delta, so a
            // class whose tiles disagreed agrees after a paint (a class that agreed gets what it got before)
            const SRef first = c.members[c.first[k]];
            const uint8_t blend = uint8_t( std::clamp<int64_t>(
                int64_t( Sample( copy.tiles[first.tile], first.sampleId ).blend ) + delta, 0, 255 ) );
            for ( uint32_t m = c.first[k]; m < c.first[k + 1]; ++m ) {
                const SRef r = c.members[m]; ESample& a = Sample( copy.tiles[r.tile], r.sampleId );
                if ( blend != a.blend ) { a.blend = blend; changedTiles[r.tile] = true; ++changed; }
            }
        }
        if ( material && ( roleMask & 7 ) ) {
            struct Cap { uint16_t tile; uint32_t tri, pos; std::array<uint32_t, 3> classes; bool inside; };
            std::vector<Cap> caps; size_t seed = SIZE_MAX;
            for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
                const ETile& t = *s.tiles[ti];
                for ( uint32_t tr = 0; tr < t.tri.size(); ++tr ) { for ( uint32_t j = 0; j < t.tri[tr].size(); ++j ) {
                    const ESpan& span = t.tri[tr][j]; Cap cap{ uint16_t( ti ), tr, j, {}, false }; int64_t sx = 0, sy = 0;
                    for ( uint32_t v = 0; v < 3; ++v ) {
                        const uint32_t id = span.smp[( p.bottom ? 0 : 3 ) + v]; const ESample& a = Sample( t, id );
                        cap.classes[v] = ClassOfSample( s, c, uint16_t( ti ), id ); sx += int64_t( t.origin[0] ) + a.x; sy += int64_t( t.origin[1] ) + a.y;
                    }
                    if ( d.cx16 >= INT64_MIN / 3 && d.cx16 <= INT64_MAX / 3 && d.cy16 >= INT64_MIN / 3 && d.cy16 <= INT64_MAX / 3 ) {
                        const uint64_t dx = Distance( 16 * sx, 3 * d.cx16 ), dy = Distance( 16 * sy, 3 * d.cy16 ), r = uint64_t( d.radius ) * 48;
                        cap.inside = dx < r && dy < r && dx * dx + dy * dy < r * r;
                    }
                    if ( ti == p.tile && span.id == p.spanId ) { seed = caps.size(); }
                    caps.push_back( cap );
                } }
            }
            std::vector<bool> seen( caps.size(), false ); std::vector<size_t> queue;
            if ( seed != SIZE_MAX && caps[seed].inside ) { seen[seed] = true; queue.push_back( seed ); }
            for ( size_t at = 0; at < queue.size(); ++at ) {
                const Cap& a = caps[queue[at]];
                for ( size_t b = 0; b < caps.size(); ++b ) { if ( !seen[b] && caps[b].inside ) {
                    uint32_t common = 0;
                    for ( uint32_t ca : a.classes ) { if ( std::find( caps[b].classes.begin(), caps[b].classes.end(), ca ) != caps[b].classes.end() ) { ++common; } }
                    if ( common >= 2 ) { seen[b] = true; queue.push_back( b ); }
                } }
            }
            std::vector<uint32_t> index( s.tiles.size(), UINT32_MAX );
            for ( size_t ci : queue ) {
                const Cap& cap = caps[ci]; ETile& t = copy.tiles[cap.tile];
                if ( index[cap.tile] == UINT32_MAX ) {
                    const auto it = std::find( t.mats.begin(), t.mats.end(), material );
                    if ( it == t.mats.end() ) {
                        if ( t.mats.size() > UINT16_MAX ) { return Refuse( et::DIAG_MATERIAL ); }
                        index[cap.tile] = uint32_t( t.mats.size() ); t.mats.emplace_back( material );
                    } else { index[cap.tile] = uint32_t( it - t.mats.begin() ); }
                }
                ESpan& span = t.tri[cap.tri][cap.pos]; bool edit = false;
                for ( uint32_t k = 0; k < 3; ++k ) { if ( ( roleMask & ( 1u << k ) ) && span.mat[k] != index[cap.tile] ) { span.mat[k] = uint16_t( index[cap.tile] ); edit = true; } }
                if ( edit ) { changedTiles[cap.tile] = true; ++changed; }
            }
            for ( size_t ti = 0; ti < copy.tiles.size(); ++ti ) {
                if ( !changedTiles[ti] ) { continue; }
                const ETile& t = copy.tiles[ti]; std::set<std::string> referenced;
                for ( const auto& list : t.tri ) { for ( const ESpan& span : list ) { for ( uint16_t m : span.mat ) { if ( m < t.mats.size() ) { referenced.insert( t.mats[m] ); } } } }
                if ( referenced.size() > 255 ) { KDiag kd = Diag( et::DIAG_MATERIAL ); kd.tile = uint16_t( ti ); return KOut{ REFUSED, { kd }, 0 }; }
            }
        }
        for ( size_t ti = 0; ti < copy.tiles.size(); ++ti ) { if ( changedTiles[ti] ) { GC( copy.tiles[ti] ); } }
        const auto fresh = Fresh( baseline, copy.set );
        if ( !fresh.empty() ) { return KOut{ REFUSED, { FromDiag( copy.set, fresh.front() ) }, 0 }; }
        copy.Commit( s, changedTiles ); return KOut{ EXACT, {}, changed };
    } catch ( ... ) { std::terminate(); }
}

KOut Generate( const GenParams& g, ETile* out ) {
    try {
        if ( !out ) { return Refuse( et::DIAG_RANGE ); }
        if ( g.step != 128 && g.step != 256 ) { return Refuse( et::DIAG_STEP, g.step ); }
        if ( g.kind > GEN_NOISE || !std::isfinite( g.frequency ) || g.frequency <= 0 || g.frequency > 64 ||
             g.amplitude < -32767 || g.amplitude > 32767 || std::isnan( g.roughness ) ) { return Refuse( et::DIAG_RANGE ); }
        if ( !g.mats[0] || !g.mats[1] || !g.mats[2] ) { return Refuse( et::DIAG_MATERIAL ); }
        ETile t{}; t.tileId = ( uint32_t( uint16_t( g.ty ) ) << 16 ) | uint16_t( g.tx );
        t.origin[0] = int32_t( g.tx ) * 1024; t.origin[1] = int32_t( g.ty ) * 1024; t.origin[2] = g.originZ;
        t.step = g.step; t.N = uint16_t( 1024 / g.step ); t.mats = { g.mats[0], g.mats[1], g.mats[2] };
        t.diag.resize( t.N * t.N ); t.colFlags.resize( t.N * t.N ); t.colGen.resize( t.N * t.N );
        t.tri.resize( 2 * t.N * t.N ); t.vert.resize( ( t.N + 1 ) * ( t.N + 1 ) ); t.nextSampleId = t.nextSpanId = 1;
        if ( !InRange( t, g.base ) ) { return Refuse( et::DIAG_RANGE, g.base ); }
        for ( uint32_t j = 0; j <= t.N; ++j ) { for ( uint32_t i = 0; i <= t.N; ++i ) {
            const int32_t I = int32_t( g.tx ) * t.N + int32_t( i ), J = int32_t( g.ty ) * t.N + int32_t( j );
            int64_t top = g.height;
            if ( g.kind == GEN_NOISE ) { top += int64_t( std::floor( g.amplitude * Voronoi( double( I ) * g.step / 1024.0, double( J ) * g.step / 1024.0, g ) + 0.5 ) ); }
            if ( !InRange( t, top ) ) { return Refuse( et::DIAG_RANGE, Payload( top ) ); }
            if ( top - int64_t( g.base ) < 4 ) { return Refuse( et::DIAG_THIN, Payload( top - int64_t( g.base ) ) ); }
            auto& list = t.vert[j * ( t.N + 1 ) + i];
            list.push_back( ESample{ NewSampleId( &t ), 0, int16_t( i * t.step ), int16_t( j * t.step ), int16_t( int64_t( g.base ) - g.originZ ), 0, 0 } );
            list.push_back( ESample{ NewSampleId( &t ), 0, int16_t( i * t.step ), int16_t( j * t.step ), int16_t( top - g.originZ ), 0, 0 } );
        } }
        for ( uint32_t col = 0; col < t.diag.size(); ++col ) {
            const int32_t I = int32_t( g.tx ) * t.N + int32_t( col % t.N ), J = int32_t( g.ty ) * t.N + int32_t( col / t.N );
            t.diag[col] = uint8_t( ( uint32_t( I ) + uint32_t( J ) ) & 1 );
            for ( uint32_t tr = 0; tr < 2; ++tr ) {
                uint32_t v[3]; TriangleVertices( t.N, t.diag[col], col, tr, v );
                ESpan span{}; span.id = NewSpanId( &t ); span.mat[0] = 0; span.mat[1] = 1; span.mat[2] = 2;
                for ( uint32_t k = 0; k < 3; ++k ) { span.smp[k] = t.vert[v[k]][0].id; span.smp[k + 3] = t.vert[v[k]][1].id; }
                t.tri[col * 2 + tr].push_back( span );
            }
        }
        EditSet set{ { &t } }; const auto diags = Validate( set );
        if ( !diags.empty() ) { return KOut{ REFUSED, { FromDiag( set, diags.front() ) }, 0 }; }
        const uint32_t changed = GeneratedChanges( *out, t );
        *out = std::move( t ); return KOut{ EXACT, {}, changed };
    } catch ( ... ) { std::terminate(); }
}
} // namespace terrainedit
