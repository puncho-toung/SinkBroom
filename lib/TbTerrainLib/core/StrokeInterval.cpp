#include "TerrainEdit.h"
#include <exact/ExactTerrain.h>

#include <algorithm>
#include <array>
#include <exception>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace terrainedit {
namespace {
namespace et = exact::terrain;
using Triple = std::array<int64_t, 3>;
using StampKey = std::pair<int64_t, int64_t>;
using StampMap = std::map<StampKey, StampCol>;

KDiag Diag( uint32_t code, uint16_t tile = UINT16_MAX, uint32_t tri = UINT32_MAX,
            uint32_t span = 0, uint32_t sample = 0, int32_t a = 0, int32_t b = 0 ) {
    return KDiag{ code, tile, tri == UINT32_MAX ? UINT32_MAX : tri / 2,
        uint8_t( tri == UINT32_MAX ? UINT8_MAX : tri % 2 ), span, sample, a, b };
}
KOut Refuse( const KDiag& d ) { return KOut{ REFUSED, { d }, 0 }; }
int64_t FloorHalf( int64_t x ) { return x / 2 - ( x < 0 && x % 2 != 0 ); }

ESample* Sample( ETile& t, uint32_t id ) {
    uint32_t v = 0, p = 0;
    return FindSample( t, id, &v, &p ) ? &t.vert[v][p] : nullptr;
}
const ESample* Sample( const ETile& t, uint32_t id ) {
    uint32_t v = 0, p = 0;
    return FindSample( t, id, &v, &p ) ? &t.vert[v][p] : nullptr;
}
int64_t Height( const ETile& t, uint32_t id ) {
    const ESample* p = Sample( t, id );
    // Structural validity and referential integrity are TerrainEdit preconditions.
    if ( !p ) { std::terminate(); }
    return int64_t( t.origin[2] ) + p->z;
}
bool Same( const ESample& a, const ESample& b ) {
    return a.id == b.id && a.gen == b.gen && a.x == b.x && a.y == b.y && a.z == b.z &&
        a.blend == b.blend && a.flags == b.flags;
}
bool Same( const ESpan& a, const ESpan& b ) {
    return a.id == b.id && a.gen == b.gen && a.flags == b.flags && a.lotag == b.lotag && a.hitag == b.hitag &&
        std::equal( a.smp, a.smp + 6, b.smp ) && std::equal( a.mat, a.mat + 3, b.mat );
}
bool Same( const std::vector<ESpan>& a, const std::vector<ESpan>& b ) {
    if ( a.size() != b.size() ) { return false; }
    for ( size_t i = 0; i < a.size(); ++i ) { if ( !Same( a[i], b[i] ) ) { return false; } }
    return true;
}
bool Same( const ETile& a, const ETile& b ) {
    if ( a.tileId != b.tileId || !std::equal( a.origin, a.origin + 3, b.origin ) || a.step != b.step ||
        a.N != b.N || a.mats != b.mats || a.diag != b.diag || a.colFlags != b.colFlags ||
        a.colGen != b.colGen || a.nextSampleId != b.nextSampleId || a.nextSpanId != b.nextSpanId ||
        a.tri.size() != b.tri.size() || a.vert.size() != b.vert.size() ) { return false; }
    for ( size_t i = 0; i < a.tri.size(); ++i ) { if ( !Same( a.tri[i], b.tri[i] ) ) { return false; } }
    for ( size_t i = 0; i < a.vert.size(); ++i ) {
        if ( a.vert[i].size() != b.vert[i].size() ) { return false; }
        for ( size_t j = 0; j < a.vert[i].size(); ++j ) { if ( !Same( a.vert[i][j], b.vert[i][j] ) ) { return false; } }
    }
    return true;
}
uint32_t Changed( const ETile& a, const ETile& b ) {
    uint32_t count = 0;
    std::map<uint32_t, ESample> oldSamples, newSamples;
    std::map<uint32_t, ESpan> oldSpans, newSpans;
    for ( const auto& list : a.vert ) { for ( const ESample& p : list ) { oldSamples.emplace( p.id, p ); } }
    for ( const auto& list : b.vert ) { for ( const ESample& p : list ) { newSamples.emplace( p.id, p ); } }
    for ( const auto& list : a.tri ) { for ( const ESpan& p : list ) { oldSpans.emplace( p.id, p ); } }
    for ( const auto& list : b.tri ) { for ( const ESpan& p : list ) { newSpans.emplace( p.id, p ); } }
    for ( const auto& p : oldSamples ) {
        const auto q = newSamples.find( p.first );
        if ( q == newSamples.end() || !Same( p.second, q->second ) ) { ++count; }
    }
    for ( const auto& p : newSamples ) { if ( !oldSamples.count( p.first ) ) { ++count; } }
    for ( const auto& p : oldSpans ) {
        const auto q = newSpans.find( p.first );
        if ( q == newSpans.end() || !Same( p.second, q->second ) ) { ++count; }
    }
    for ( const auto& p : newSpans ) { if ( !oldSpans.count( p.first ) ) { ++count; } }
    for ( size_t i = 0; i < a.diag.size(); ++i ) {
        if ( a.diag[i] != b.diag[i] || a.colFlags[i] != b.colFlags[i] ||
            a.tri[2 * i].size() != b.tri[2 * i].size() || a.tri[2 * i + 1].size() != b.tri[2 * i + 1].size() ) { ++count; }
    }
    return count;
}
struct Work {
    std::vector<ETile> tiles;
    EditSet set;
    explicit Work( const EditSet& s ) : set{ {} } {
        tiles.reserve( s.tiles.size() );
        for ( const ETile* t : s.tiles ) { tiles.push_back( *t ); }
        for ( ETile& t : tiles ) { set.tiles.push_back( &t ); }
    }

};
std::vector<et::Diag> Validated( const EditSet& s ) {
    std::vector<et::Diag> d;
    if ( ValidateSet( s, &d ) == UINT32_MAX ) { std::terminate(); }
    return d;
}
std::vector<KDiag> Gate( const std::vector<et::Diag>& before, const EditSet& candidate ) {
    const auto after = Validated( candidate ); std::vector<et::Diag> fresh;
    NewDiags( before, after, &fresh );
    std::vector<KDiag> result;
    for ( const et::Diag& d : fresh ) { result.push_back( FromDiag( candidate, d ) ); }
    return result;
}
bool TriangleChanged( const ETile& a, const ETile& b, uint32_t tr ) {
    const auto& x = a.tri[tr]; const auto& y = b.tri[tr];
    if ( x.size() != y.size() ) { return true; }
    for ( size_t i = 0; i < x.size(); ++i ) {
        if ( x[i].id != y[i].id || x[i].flags != y[i].flags || x[i].lotag != y[i].lotag || x[i].hitag != y[i].hitag ||
             !std::equal( x[i].smp, x[i].smp + 6, y[i].smp ) ) { return true; }
        for ( uint32_t k = 0; k < 3; ++k ) {
            if ( x[i].mat[k] >= a.mats.size() || y[i].mat[k] >= b.mats.size() || a.mats[x[i].mat[k]] != b.mats[y[i].mat[k]] ) { return true; }
        }
    }
    return false;
}
KOut Commit( EditSet& s, Work* w, std::vector<KDiag> diags, uint32_t stroke ) {
    for ( size_t i = 0; i < s.tiles.size(); ++i ) { Stamp( *s.tiles[i], &w->tiles[i], stroke ); }
    uint32_t changed = 0; bool equal = true;
    for ( size_t i = 0; i < s.tiles.size(); ++i ) {
        equal = equal && Same( *s.tiles[i], w->tiles[i] );
        changed += Changed( *s.tiles[i], w->tiles[i] );
    }
    if ( equal && !diags.empty() ) { return KOut{ REFUSED, std::move( diags ), 0 }; }
    for ( size_t i = 0; i < s.tiles.size(); ++i ) { if ( !Same( *s.tiles[i], w->tiles[i] ) ) { *s.tiles[i] = std::move( w->tiles[i] ); } }
    return KOut{ diags.empty() ? uint8_t( EXACT ) : uint8_t( APPROXIMATED ), std::move( diags ), changed };
}
bool InRange( const ETile& t, int64_t z ) {
    const int64_t relative = z - t.origin[2];
    return relative >= INT16_MIN && relative <= INT16_MAX && z > -( int64_t( 1 ) << 18 ) && z < ( int64_t( 1 ) << 18 );
}
bool ConstantSign( const Triple& a ) {
    bool positive = false, negative = false;
    for ( int64_t z : a ) { positive = positive || z > 0; negative = negative || z < 0; }
    return !( positive && negative );
}
Triple Difference( const Triple& a, const Triple& b ) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
Triple Heights( const ETile& t, const ESpan& span, uint32_t role ) {
    return { Height( t, span.smp[role] ), Height( t, span.smp[role + 1] ), Height( t, span.smp[role + 2] ) };
}
bool AllLE( const Triple& a, const Triple& b ) { return a[0] <= b[0] && a[1] <= b[1] && a[2] <= b[2]; }
bool AllLT( const Triple& a, const Triple& b ) { return a[0] < b[0] && a[1] < b[1] && a[2] < b[2]; }
bool AllZero( const Triple& a ) { return a[0] == 0 && a[1] == 0 && a[2] == 0; }

struct Foot {
    uint16_t tile;
    uint32_t tri;
    std::array<uint32_t, 3> vertex;
    std::array<StampKey, 3> key;
};
std::vector<Foot> Footprint( const EditSet& s, const StampMap& stamp ) {
    std::vector<Foot> result;
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
        const ETile& t = *s.tiles[ti];
        if ( !t.step ) { continue; }
        for ( uint32_t tr = 0; tr < t.tri.size(); ++tr ) {
            // Reviewer fix: a HOLE (incl. DETACHED) column belongs to hand brushes; stamps leave it alone
            // (an Add into it would break I1's HOLE rule and refuse the whole stroke as canonical).
            if ( t.colFlags[tr / 2] & et::COL_HOLE ) { continue; }
            Foot f{ uint16_t( ti ), tr, {}, {} }; TriangleVertices( t.N, t.diag[tr / 2], tr / 2, tr % 2, f.vertex.data() );
            bool found = true;
            for ( uint32_t k = 0; k < 3; ++k ) {
                const int64_t x = int64_t( t.origin[0] ) + int64_t( f.vertex[k] % ( t.N + 1 ) ) * t.step;
                const int64_t y = int64_t( t.origin[1] ) + int64_t( f.vertex[k] / ( t.N + 1 ) ) * t.step;
                if ( x % t.step || y % t.step ) { found = false; break; }
                f.key[k] = StampKey{ x / t.step, y / t.step };
                if ( !stamp.count( f.key[k] ) ) { found = false; break; }
            }
            if ( found ) { result.push_back( f ); }
        }
    }
    return result;
}
void Bounds( const Foot& f, const StampMap& stamp, Triple* a, Triple* b, std::array<bool, 3>* empty ) {
    for ( uint32_t k = 0; k < 3; ++k ) {
        const StampCol& p = stamp.find( f.key[k] )->second;
        ( *empty )[k] = p.lo >= p.hi;
        ( *a )[k] = ( *empty )[k] ? FloorHalf( int64_t( p.lo ) + p.hi ) : p.lo;
        ( *b )[k] = ( *empty )[k] ? ( *a )[k] : p.hi;
    }
}

// The wrapper owns storage, policy and set-level validation. T7 owns all record edits.
// Every retry starts from the same immutable Pack; its two spare halves hold the
// largest intermediate state, and a refusal never changes input.
template<class Call>
exact::Status EditTile( const EditSet& context, uint16_t tile, const ETile& input, size_t operations,
                        const char* const names[3], ETile* output, Call call, KDiag* error ) {
    Packed packed{};
    const exact::Status packedStatus = Pack( input, &packed );
    if ( packedStatus != exact::OK ) {
        *error = Diag( packedStatus == exact::CAPACITY ? et::DIAG_CAPS : et::DIAG_CANONICAL, tile );
        return packedStatus;
    }
    uint16_t material[3]{};
    if ( names ) {
        for ( uint32_t k = 0; k < 3; ++k ) {
            if ( !names[k] ) { *error = Diag( et::DIAG_MATERIAL, tile ); return exact::BADINPUT; }
            const auto at = std::find( packed.mats.begin(), packed.mats.end(), names[k] );
            if ( at == packed.mats.end() ) {
                if ( packed.mats.size() >= 255 ) { *error = Diag( et::DIAG_MATERIAL, tile ); return exact::BADINPUT; }
                material[k] = uint16_t( packed.mats.size() ); packed.mats.emplace_back( names[k] );
            } else { material[k] = uint16_t( at - packed.mats.begin() ); }
        }
        RebindPacked( &packed );
    }
    uint64_t halfSpans = packed.spans.size() + operations + 8;
    uint64_t halfSamples = packed.samples.size() + 6 * operations + 8;
    for ( uint32_t retry = 0; retry <= 4; ++retry ) {
        const uint64_t ns = packed.spans.size() + 2 * halfSpans, nv = packed.samples.size() + 2 * halfSamples;
        if ( ns > UINT32_MAX || nv > UINT32_MAX ) { *error = Diag( et::DIAG_CAPS, tile ); return exact::CAPACITY; }
        auto columns = packed.cols; std::vector<et::Span> spans( static_cast<size_t>( ns ) );
        std::vector<et::Sample> samples( static_cast<size_t>( nv ) );
        std::copy( packed.spans.begin(), packed.spans.end(), spans.begin() );
        std::copy( packed.samples.begin(), packed.samples.end(), samples.begin() );
        et::Tile view = packed.view; view.cols = columns.data(); view.spans = spans.data(); view.samples = samples.data();
        et::TileEdit edit{ &view, columns.data(), spans.data(), samples.data(), uint32_t( ns ), uint32_t( nv ), input.nextSpanId, input.nextSampleId };
        et::Diag diag{};
        const exact::Status status = call( &edit, material, &diag );
        if ( status == exact::CAPACITY && retry < 4 ) { halfSpans *= 2; halfSamples *= 2; continue; }
        if ( status != exact::OK ) {
            *error = diag.code ? FromDiag( context, diag ) : Diag( status == exact::CAPACITY ? et::DIAG_CAPS : et::DIAG_CANONICAL, tile );
            return status;
        }
        ETile candidate{};
        const exact::Status unpacked = Unpack( view, &candidate );
        if ( unpacked != exact::OK ) { *error = Diag( unpacked == exact::CAPACITY ? et::DIAG_CAPS : et::DIAG_CANONICAL, tile ); return unpacked; }
        candidate.nextSpanId = std::max( input.nextSpanId, edit.nextSpanId );
        candidate.nextSampleId = std::max( input.nextSampleId, edit.nextSampleId );
        // T7 no-ops leave even unused editor materials and orphan records alone.
        ETile canonical{};
        if ( Unpack( packed.view, &canonical ) != exact::OK ) { std::terminate(); }
        canonical.nextSpanId = input.nextSpanId; canonical.nextSampleId = input.nextSampleId;
        if ( Same( canonical, candidate ) ) { *output = input; }
        else { *output = std::move( candidate ); }
        return exact::OK;
    }
    *error = Diag( et::DIAG_CAPS, tile ); return exact::CAPACITY;
}

bool TileInput( const EditSet& s, uint16_t tile, uint32_t stroke, KDiag* error ) {
    ETile checked{};
    return EditTile( s, tile, *s.tiles[tile], 0, nullptr, &checked,
        [&]( et::TileEdit* edit, const uint16_t*, et::Diag* d ) {
            return et::ApplyIntervalsEx( edit, nullptr, 0, stroke, d );
        }, error ) == exact::OK;
}

bool OpBounds( const ETile& t, const Foot& f, uint32_t span, bool add, const Triple& lo, const Triple& hi,
               std::vector<et::IntervalOp>* ops, KDiag* error ) {
    et::IntervalOp op{}; op.column = f.tri / 2; op.tri = f.tri % 2; op.span = uint8_t( span ); op.add = add;
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( !InRange( t, lo[k] ) || !InRange( t, hi[k] ) ) { *error = Diag( et::DIAG_RANGE, f.tile, f.tri ); return false; }
        op.lo[k] = int16_t( lo[k] - t.origin[2] ); op.hi[k] = int16_t( hi[k] - t.origin[2] );
    }
    ops->push_back( op ); return true;
}
struct PolicyDiag { KDiag diag; bool always; };
bool CarvePolicy( const ETile& t, const Foot& f, const StampMap& stamp, std::vector<et::IntervalOp>* ops,
                  std::vector<PolicyDiag>* diags, KDiag* error ) {
    Triple a{}, b{}; std::array<bool, 3> empty{}; Bounds( f, stamp, &a, &b, &empty );
    if ( empty[0] && empty[1] && empty[2] ) { return true; }
    const auto& original = t.tri[f.tri];
    for ( uint32_t si = 0; si < original.size(); ++si ) {
        const ESpan& span = original[si]; const Triple B = Heights( t, span, 0 ), T = Heights( t, span, 3 );
        Triple ea = a, eb = b;
        for ( uint32_t k = 0; k < 3; ++k ) { if ( empty[k] ) { ea[k] = eb[k] = std::clamp( a[k], B[k], T[k] ); } }
        if ( AllLE( eb, B ) || AllLE( T, ea ) ) { continue; }
        Triple L{}, U{};
        for ( uint32_t k = 0; k < 3; ++k ) { L[k] = std::clamp( ea[k], B[k], T[k] ); U[k] = std::clamp( eb[k], B[k], T[k] ); }
        const bool lower = !AllZero( Difference( L, B ) ), upper = !AllZero( Difference( T, U ) );
        if ( lower && upper && L == U ) { continue; }
        bool thin = false;
        if ( lower ) { const Triple h = Difference( L, B ); if ( *std::max_element( h.begin(), h.end() ) < 4 ) {
            thin = true; for ( uint32_t k = 0; k < 3; ++k ) { L[k] = std::min( B[k] + 4, T[k] ); }
        } }
        if ( upper ) { const Triple h = Difference( T, U ); if ( *std::max_element( h.begin(), h.end() ) < 4 ) {
            thin = true; for ( uint32_t k = 0; k < 3; ++k ) { U[k] = std::max( T[k] - 4, B[k] ); }
        } }
        if ( thin && lower && upper && ( L[0] >= U[0] || L[1] >= U[1] || L[2] >= U[2] ) ) {
            diags->push_back( { Diag( et::DIAG_THIN, f.tile, f.tri, span.id ), true } ); continue;
        }
        if ( ( lower && !upper && L == T ) || ( upper && !lower && U == B ) ) { continue; }
        if ( !OpBounds( t, f, si, false, lower ? L : B, upper ? U : T, ops, error ) ) { return false; }
        if ( thin ) { diags->push_back( { Diag( et::DIAG_THIN, f.tile, f.tri, span.id ), false } ); }
        if ( !ConstantSign( Difference( T, ea ) ) || !ConstantSign( Difference( ea, B ) ) ||
             !ConstantSign( Difference( T, eb ) ) || !ConstantSign( Difference( eb, B ) ) ) {
            diags->push_back( { Diag( K_APPROX, f.tile, f.tri, span.id ), false } );
        }
    }
    return true;
}
bool AddPolicy( const ETile& t, const Foot& f, const StampMap& stamp, std::vector<et::IntervalOp>* ops,
                std::vector<PolicyDiag>* diags, KDiag* error ) {
    Triple a{}, b{}; std::array<bool, 3> empty{}; Bounds( f, stamp, &a, &b, &empty );
    if ( empty[0] && empty[1] && empty[2] ) { return true; }
    const auto& original = t.tri[f.tri]; size_t lo = original.size(), hi = 0;
    for ( size_t i = 0; i < original.size(); ++i ) {
        const Triple B = Heights( t, original[i], 0 ), T = Heights( t, original[i], 3 );
        for ( uint32_t k = 0; k < 3; ++k ) { if ( a[k] <= T[k] && b[k] >= B[k] ) { lo = std::min( lo, i ); hi = std::max( hi, i ); } }
    }
    if ( lo == original.size() ) {
        for ( size_t gap = 0; gap <= original.size(); ++gap ) {
            if ( ( gap && !AllLT( Heights( t, original[gap - 1], 3 ), a ) ) ||
                 ( gap < original.size() && !AllLT( b, Heights( t, original[gap], 0 ) ) ) ) { continue; }
            return OpBounds( t, f, uint32_t( gap ), true, a, b, ops, error );
        }
        for ( size_t i = 0; i < original.size(); ++i ) {
            if ( !AllLT( b, Heights( t, original[i], 0 ) ) && !AllLT( Heights( t, original[i], 3 ), a ) ) { lo = std::min( lo, i ); hi = std::max( hi, i ); }
        }
        if ( lo == original.size() ) { *error = Diag( et::DIAG_ORDER, f.tile, f.tri ); return false; }
    }
    Triple B{}, T{};
    for ( ;; ) {
        B = Heights( t, original[lo], 0 ); T = Heights( t, original[hi], 3 );
        for ( uint32_t k = 0; k < 3; ++k ) { B[k] = std::min( B[k], a[k] ); T[k] = std::max( T[k], b[k] ); }
        bool extendLow = false, extendHigh = false;
        if ( lo ) { const Triple prev = Heights( t, original[lo - 1], 3 );
            for ( uint32_t k = 0; k < 3; ++k ) {
                const bool pinch = B[k] == Height( t, original[lo].smp[k] ) && original[lo].smp[k] == original[lo - 1].smp[k + 3];
                extendLow = extendLow || ( B[k] <= prev[k] && !pinch );
            }
        }
        if ( hi + 1 < original.size() ) { const Triple next = Heights( t, original[hi + 1], 0 );
            for ( uint32_t k = 0; k < 3; ++k ) {
                const bool pinch = T[k] == Height( t, original[hi].smp[k + 3] ) && original[hi].smp[k + 3] == original[hi + 1].smp[k];
                extendHigh = extendHigh || ( T[k] >= next[k] && !pinch );
            }
        }
        if ( !extendLow && !extendHigh ) { break; }
        if ( extendLow ) { --lo; } if ( extendHigh ) { ++hi; }
    }
    bool exact = true;
    for ( size_t i = lo; i <= hi; ++i ) {
        const Triple oldB = Heights( t, original[i], 0 ), oldT = Heights( t, original[i], 3 );
        exact = exact && AllLE( a, oldT ) && AllLE( oldB, b ) && ConstantSign( Difference( a, oldB ) ) && ConstantSign( Difference( b, oldT ) );
    }
    if ( !OpBounds( t, f, uint32_t( lo ), true, B, T, ops, error ) ) { return false; }
    if ( !exact ) { diags->push_back( { Diag( K_APPROX, f.tile, f.tri, original[lo].id ), false } ); }
    return true;
}

// Each tile's edit starts from the same input tile, never from a failed spare tail.
bool IntervalAttempt( const EditSet& before, const StampMap& stamp, const std::vector<Foot>& footprint,
                      const char* const mats[3], bool add, uint32_t stroke, Work* w,
                      std::vector<KDiag>* diags, KDiag* error ) {
    std::vector<std::vector<et::IntervalOp>> ops( before.tiles.size() ); std::vector<PolicyDiag> policy;
    std::vector<bool> touched( before.tiles.size(), false );
    for ( const Foot& f : footprint ) { touched[f.tile] = true; }
    // T7's input verdict precedes policy (which requires ordered span bounds),
    // even when the eventual operation changes no span or has an invalid name.
    for ( size_t ti = 0; ti < touched.size(); ++ti ) { if ( touched[ti] ) {
        if ( !TileInput( before, uint16_t( ti ), stroke, error ) ) { return false; }
    } }
    for ( const Foot& f : footprint ) {
        if ( add ? !AddPolicy( *before.tiles[f.tile], f, stamp, &ops[f.tile], &policy, error ) :
                   !CarvePolicy( *before.tiles[f.tile], f, stamp, &ops[f.tile], &policy, error ) ) { return false; }
    }
    if ( add && !mats ) { *error = Diag( et::DIAG_MATERIAL ); return false; }
    for ( size_t ti = 0; ti < ops.size(); ++ti ) {
        if ( ops[ti].empty() ) { continue; }
        const auto apply = [&]( const std::vector<et::IntervalOp>& source, ETile* out ) {
            return EditTile( before, uint16_t( ti ), *before.tiles[ti], source.size(), add && !source.empty() ? mats : nullptr, out,
                [&]( et::TileEdit* edit, const uint16_t material[3], et::Diag* d ) {
                    auto actual = source;
                    if ( add ) { for ( auto& op : actual ) { std::copy( material, material + 3, op.material ); } }
                    return et::ApplyIntervalsEx( edit, actual.data(), uint32_t( actual.size() ), stroke, d );
                }, error );
        };
        // Rev R (A2): T7 refuses no contact and offers no approximation, so a refusal is final.
        if ( apply( ops[ti], &w->tiles[ti] ) != exact::OK ) { return false; }
    }
    for ( const PolicyDiag& p : policy ) {
        const uint32_t tr = 2 * p.diag.column + p.diag.tri;
        if ( p.always || TriangleChanged( *before.tiles[p.diag.tile], w->tiles[p.diag.tile], tr ) ) { diags->push_back( p.diag ); }
    }
    return true;
}

KOut Interval( EditSet& s, const StampCol* cols, uint32_t n, const char* const mats[3], bool add, uint32_t stroke ) {
    if ( !stroke || ( n && !cols ) ) { return Refuse( Diag( et::DIAG_RANGE ) ); }
    StampMap stamp;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( !stamp.emplace( StampKey{ cols[i].I, cols[i].J }, cols[i] ).second ) { return Refuse( Diag( et::DIAG_RANGE ) ); }
    }
    const auto footprint = Footprint( s, stamp ); bool nonempty = false;
    for ( const Foot& f : footprint ) { for ( const StampKey& key : f.key ) {
        const StampCol& p = stamp.find( key )->second; nonempty = nonempty || p.lo < p.hi;
    } }
    if ( !nonempty ) { return Refuse( Diag( K_EMPTY ) ); }
    const auto baseline = Validated( s ); Work initial( s ); std::vector<KDiag> diags; KDiag error{};
    if ( !IntervalAttempt( s, stamp, footprint, mats, add, stroke, &initial, &diags, &error ) ) { return Refuse( error ); }
    const auto fresh = Gate( baseline, initial.set ); if ( !fresh.empty() ) { return Refuse( fresh.front() ); }
    return Commit( s, &initial, std::move( diags ), stroke );
}

struct Pair { uint32_t a, b; KDiag where; };
bool Adjacent( const EditSet& s, const Classes& c, uint32_t a, uint32_t b ) {
    for ( uint32_t i = c.first[a]; i < c.first[a + 1]; ++i ) {
        const SRef& ar = c.members[i];
        for ( uint32_t j = c.first[b]; j < c.first[b + 1]; ++j ) {
            const SRef& br = c.members[j]; if ( ar.tile != br.tile ) { continue; }
            uint32_t av = 0, bv = 0;
            if ( !FindSample( *s.tiles[ar.tile], ar.sampleId, &av, nullptr ) ||
                !FindSample( *s.tiles[br.tile], br.sampleId, &bv, nullptr ) || av != bv ) { return false; }
            auto list = s.tiles[ar.tile]->vert[av];
            std::sort( list.begin(), list.end(), []( const ESample& x, const ESample& y ) { return std::tie( x.z, x.id ) < std::tie( y.z, y.id ); } );
            size_t ai = list.size(), bi = list.size();
            for ( size_t k = 0; k < list.size(); ++k ) { if ( list[k].id == ar.sampleId ) { ai = k; } if ( list[k].id == br.sampleId ) { bi = k; } }
            if ( ai + 1 != bi && bi + 1 != ai ) { return false; }
        }
    }
    return true;
}
bool PickPairs( const EditSet& s, const Classes& c, const std::vector<PinchPick>& picks, std::vector<Pair>* pairs, KDiag* error ) {
    std::set<std::pair<uint32_t, uint32_t>> seen;
    for ( const PinchPick& p : picks ) {
        uint32_t tr = 0, at = 0;
        if ( p.tile >= s.tiles.size() || ( p.vertexMask & ~7u ) || !FindSpan( *s.tiles[p.tile], p.spanId, &tr, &at ) || at + 1 >= s.tiles[p.tile]->tri[tr].size() ) {
            *error = Diag( K_ADJACENT, p.tile, UINT32_MAX, p.spanId ); return false;
        }
        const auto& list = s.tiles[p.tile]->tri[tr];
        for ( uint32_t k = 0; k < 3; ++k ) { if ( p.vertexMask & ( 1u << k ) ) {
            const uint32_t sa = list[at].smp[k + 3], sb = list[at + 1].smp[k];
            if ( sa == sb ) { continue; }
            const uint32_t a = ClassOfSample( s, c, p.tile, sa ), b = ClassOfSample( s, c, p.tile, sb );
            const KDiag d = Diag( K_ADJACENT, p.tile, tr, p.spanId, sa );
            if ( a == NO_CLASS || b == NO_CLASS || !Adjacent( s, c, a, b ) ) { *error = d; return false; }
            if ( seen.emplace( a, b ).second ) { pairs->push_back( Pair{ a, b, d } ); }
        } }
    }
    return true;
}
uint32_t Resolve( const std::map<uint32_t, uint32_t>& replacement, uint32_t id ) {
    auto p = replacement.find( id );
    while ( p != replacement.end() && p->second != id ) { id = p->second; p = replacement.find( id ); }
    return id;
}
// T7 substitutes references throughout one tile. This map only tracks the old
// IDs through those substitutions; it never performs a record edit itself.
using Replacements = std::vector<std::map<uint32_t, uint32_t>>;
exact::Status PinchCall( Work* w, uint16_t tile, uint32_t tr, uint32_t pos, uint8_t mask,
                         uint32_t stroke, Replacements* replacements, KDiag* error, bool* changed ) {
    const ETile before = w->tiles[tile]; const ESpan& a = before.tri[tr][pos]; const ESpan& b = before.tri[tr][pos + 1];
    const exact::Status status = EditTile( w->set, tile, before, 1, nullptr, &w->tiles[tile],
        [&]( et::TileEdit* edit, const uint16_t*, et::Diag* d ) {
            return et::PinchVerticesEx( edit, tr / 2, tr % 2, pos, mask, stroke, d );
        }, error );
    *changed = status == exact::OK && !Same( before, w->tiles[tile] );
    if ( *changed ) { for ( uint32_t k = 0; k < 3; ++k ) {
        if ( ( mask & ( 1u << k ) ) && a.smp[k + 3] != b.smp[k] ) { ( *replacements )[tile][b.smp[k]] = a.smp[k + 3]; }
    } }
    return status;
}
std::map<uint16_t, std::pair<uint32_t, uint32_t>> PairMembers( const Classes& c, const Pair& pair ) {
    std::map<uint16_t, std::pair<uint32_t, uint32_t>> result;
    for ( uint32_t i = c.first[pair.a]; i < c.first[pair.a + 1]; ++i ) { const SRef r = c.members[i]; result[r.tile].first = r.sampleId; }
    for ( uint32_t i = c.first[pair.b]; i < c.first[pair.b + 1]; ++i ) { const SRef r = c.members[i]; result[r.tile].second = r.sampleId; }
    return result;
}
KOut PinchImpl( EditSet& s, const PinchPick* picks, uint32_t n, uint8_t mode, uint32_t stroke ) {
    if ( !stroke || mode > PINCH_MID || ( n && !picks ) ) { return Refuse( Diag( et::DIAG_RANGE ) ); }
    std::vector<PinchPick> selected; if ( n ) { selected.assign( picks, picks + n ); }
    Classes originalClasses; BuildClasses( s, &originalClasses ); std::vector<Pair> pairs; KDiag error{};
    if ( !PickPairs( s, originalClasses, selected, &pairs, &error ) ) { return Refuse( error ); }
    const auto baseline = Validated( s ); Work w( s ); Replacements replacements( s.tiles.size() ); std::vector<KDiag> diags;
    for ( const PinchPick& pick : selected ) {
        uint32_t tr = 0, pos = 0;
        if ( !FindSpan( w.tiles[pick.tile], pick.spanId, &tr, &pos ) || pos + 1 >= w.tiles[pick.tile].tri[tr].size() ) { continue; }
        const auto& list = w.tiles[pick.tile].tri[tr]; uint8_t mask = 0;
        uint32_t oldTri = 0, oldPos = 0; FindSpan( *s.tiles[pick.tile], pick.spanId, &oldTri, &oldPos );
        const auto& oldList = s.tiles[pick.tile]->tri[oldTri];
        for ( uint32_t k = 0; k < 3; ++k ) {
            const uint32_t a = Resolve( replacements[pick.tile], oldList[oldPos].smp[k + 3] );
            const uint32_t b = Resolve( replacements[pick.tile], oldList[oldPos + 1].smp[k] );
            if ( ( pick.vertexMask & ( 1u << k ) ) && a != b && list[pos].smp[k + 3] == a && list[pos + 1].smp[k] == b ) { mask |= uint8_t( 1u << k ); }
        }
        if ( !mask ) { continue; }
        // Rev R: T7 admits point and line pinches and offers no approximation; a pinch it still refuses is final.
        bool changed = false;
        const exact::Status status = PinchCall( &w, pick.tile, tr, pos, mask, stroke, &replacements, &error, &changed );
        if ( status == exact::NONCONFORMING && error.code == et::DIAG_PINCH ) { return Refuse( Diag( et::DIAG_PINCH, pick.tile, tr, pick.spanId ) ); }
        if ( status != exact::OK ) { return Refuse( error ); }
    }
    // On other copies, one line may become representable only after a different
    // triangle closes its first endpoint. Retry DIAG_PINCH while any call changes
    // records, resolving current span positions and still-distinct IDs each pass.
    for ( ;; ) {
        bool progress = false;
        for ( size_t ti = 0; ti < w.tiles.size(); ++ti ) {
            std::set<std::pair<uint32_t, uint32_t>> wanted;
            for ( const Pair& pair : pairs ) {
                const auto members = PairMembers( originalClasses, pair ); const auto at = members.find( uint16_t( ti ) );
                if ( at == members.end() || !at->second.first || !at->second.second ) { continue; }
                wanted.emplace( Resolve( replacements[ti], at->second.first ), Resolve( replacements[ti], at->second.second ) );
            }
            for ( uint32_t tr = 0; tr < w.tiles[ti].tri.size(); ++tr ) {
                for ( uint32_t pos = 0; pos + 1 < w.tiles[ti].tri[tr].size(); ++pos ) {
                    const auto& list = w.tiles[ti].tri[tr]; uint8_t mask = 0;
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const uint32_t a = list[pos].smp[k + 3], b = list[pos + 1].smp[k];
                        if ( a != b && wanted.count( { a, b } ) ) { mask |= uint8_t( 1u << k ); }
                    }
                    if ( !mask ) { continue; }
                    bool changed = false;
                    const exact::Status status = PinchCall( &w, uint16_t( ti ), tr, pos, mask, stroke, &replacements, &error, &changed );
                    if ( status == exact::NONCONFORMING && error.code == et::DIAG_PINCH ) { continue; }
                    if ( status != exact::OK ) { return Refuse( error ); }
                    if ( changed ) { progress = true; break; }
                }
            }
        }
        if ( !progress ) { break; }
    }
    for ( const Pair& pair : pairs ) {
        for ( const auto& entry : PairMembers( originalClasses, pair ) ) {
            if ( !entry.second.first || !entry.second.second ) { continue; }
            const auto& replacement = replacements[entry.first];
            const uint32_t a = Resolve( replacement, entry.second.first ), b = Resolve( replacement, entry.second.second );
            if ( a != b && ( Sample( w.tiles[entry.first], a ) || Sample( w.tiles[entry.first], b ) ) ) {
                KDiag d = pair.where; d.code = et::DIAG_PINCH; return Refuse( d );
            }
        }
    }
    std::vector<bool> modeValidated( s.tiles.size(), false );
    std::set<std::pair<uint16_t, uint32_t>> loweredVertices;
    Classes current; BuildClasses( w.set, &current ); std::vector<int64_t> target( NumClasses( current ) );
    for ( uint32_t k = 0; k < target.size(); ++k ) { const SRef r = current.members[current.first[k]]; target[k] = Height( w.tiles[r.tile], r.sampleId ); }
    for ( const Pair& pair : pairs ) {
        const SRef ar = originalClasses.members[originalClasses.first[pair.a]], br = originalClasses.members[originalClasses.first[pair.b]];
        const int64_t za = Height( *s.tiles[ar.tile], ar.sampleId ), zb = Height( *s.tiles[br.tile], br.sampleId );
        const int64_t z = mode == PINCH_LOWER ? za : mode == PINCH_UPPER ? zb : FloorHalf( za + zb );
        for ( const auto& entry : PairMembers( originalClasses, pair ) ) {
            const uint16_t ti = entry.first;
            for ( uint32_t oldId : { entry.second.first, entry.second.second } ) {
                if ( !oldId ) { continue; }
                const uint32_t id = Resolve( replacements[ti], oldId ); ESample* sample = Sample( w.tiles[ti], id );
                if ( !sample ) { continue; } // A completely closed gap is now inside the merged span.
                const bool moves = int64_t( w.tiles[ti].origin[2] ) + sample->z != z && ( mode != PINCH_LOWER || !entry.second.first );
                if ( moves && !modeValidated[ti] ) {
                    if ( !TileInput( s, ti, stroke, &error ) ) { return Refuse( error ); }
                    modeValidated[ti] = true;
                }
                if ( !InRange( w.tiles[ti], z ) ) { KDiag d = pair.where; d.code = et::DIAG_RANGE; return Refuse( d ); }
                if ( mode == PINCH_LOWER ) {
                    if ( !entry.second.first ) {
                        uint32_t vertex = 0; FindSample( w.tiles[ti], id, &vertex, nullptr );
                        sample->z = int16_t( z - w.tiles[ti].origin[2] ); loweredVertices.emplace( ti, vertex );
                    }
                } else {
                    const uint32_t cls = ClassOfSample( w.set, current, ti, id );
                    if ( cls != NO_CLASS ) { target[cls] = z; }
                }
            }
        }
    }
    for ( const auto& ref : loweredVertices ) {
        auto& list = w.tiles[ref.first].vert[ref.second];
        std::sort( list.begin(), list.end(), []( const ESample& a, const ESample& b ) { return std::tie( a.z, a.id ) < std::tie( b.z, b.id ); } );
    }
    if ( mode != PINCH_LOWER ) {
        const KOut moved = ZApply( w.set, current, target, true );
        if ( moved.outcome != EXACT ) { return moved.diags.empty() ? Refuse( Diag( et::DIAG_RANGE ) ) : Refuse( moved.diags.front() ); }
    }
    const auto fresh = Gate( baseline, w.set ); if ( !fresh.empty() ) { return Refuse( fresh.front() ); }
    return Commit( s, &w, std::move( diags ), stroke );
}
} // namespace

KOut Add( EditSet& s, const StampCol* cols, uint32_t n, const char* const mats[3], uint32_t strokeId ) {
    try { return Interval( s, cols, n, mats, true, strokeId ); } catch ( ... ) { std::terminate(); }
}
KOut Carve( EditSet& s, const StampCol* cols, uint32_t n, uint32_t strokeId ) {
    try { return Interval( s, cols, n, nullptr, false, strokeId ); } catch ( ... ) { std::terminate(); }
}
KOut Pinch( EditSet& s, const PinchPick* picks, uint32_t n, uint8_t mode, uint32_t strokeId ) {
    try { return PinchImpl( s, picks, n, mode, strokeId ); } catch ( ... ) { std::terminate(); }
}
KOut Detach( EditSet& s, const ColRef* cols, uint32_t n, uint32_t strokeId ) {
    try {
        if ( !strokeId || ( n && !cols ) ) { return Refuse( Diag( et::DIAG_RANGE ) ); }
        std::vector<std::vector<uint32_t>> listed( s.tiles.size() );
        for ( uint32_t i = 0; i < n; ++i ) {
            if ( cols[i].tile >= s.tiles.size() || cols[i].column >= s.tiles[cols[i].tile]->diag.size() ) { return Refuse( Diag( et::DIAG_RANGE, cols[i].tile ) ); }
            listed[cols[i].tile].push_back( cols[i].column );
        }
        const auto baseline = Validated( s ); Classes classes; BuildClasses( s, &classes ); Work w( s );
        std::set<std::pair<uint16_t, uint32_t>> pin;
        for ( size_t ti = 0; ti < listed.size(); ++ti ) {
            if ( listed[ti].empty() ) { continue; }
            const ETile& t = *s.tiles[ti];
            for ( uint32_t col : listed[ti] ) {
                if ( t.colFlags[col] & et::COL_HOLE ) { continue; }
                const uint32_t sw = ( col / t.N ) * ( t.N + 1 ) + col % t.N;
                for ( uint32_t v : { sw, sw + 1, sw + t.N + 1, sw + t.N + 2 } ) {
                    for ( const ESample& p : t.vert[v] ) { pin.emplace( uint16_t( ti ), ClassOfSample( s, classes, uint16_t( ti ), p.id ) ); }
                }
            }
            KDiag error{};
            const exact::Status status = EditTile( s, uint16_t( ti ), t, listed[ti].size(), nullptr, &w.tiles[ti],
                [&]( et::TileEdit* edit, const uint16_t*, et::Diag* d ) {
                    return et::DetachColumnsEx( edit, listed[ti].data(), uint32_t( listed[ti].size() ), strokeId, d );
                }, &error );
            if ( status != exact::OK ) { return Refuse( error ); }
        }
        std::vector<bool> closureValidated( s.tiles.size(), false );
        for ( const auto& entry : pin ) {
            const uint32_t cls = entry.second; if ( cls == NO_CLASS ) { continue; }
            for ( uint32_t i = classes.first[cls]; i < classes.first[cls + 1]; ++i ) {
                const SRef p = classes.members[i];
                if ( p.tile != entry.first ) {
                    ESample* sample = Sample( w.tiles[p.tile], p.sampleId );
                    if ( sample && !( sample->flags & et::SAMPLE_PINNED ) ) {
                        if ( !closureValidated[p.tile] ) {
                            KDiag error{}; if ( !TileInput( s, p.tile, strokeId, &error ) ) { return Refuse( error ); }
                            closureValidated[p.tile] = true;
                        }
                        sample->flags |= et::SAMPLE_PINNED;
                    }
                }
            }
        }
        const auto fresh = Gate( baseline, w.set ); if ( !fresh.empty() ) { return Refuse( fresh.front() ); }
        return Commit( s, &w, {}, strokeId );
    } catch ( ... ) { std::terminate(); }
}
} // namespace terrainedit
