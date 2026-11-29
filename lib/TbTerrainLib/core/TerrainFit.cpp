#include "TerrainFit.h"
#include "TerrainBudget.h"
#include <exact/ExactTerrain.h>

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <tuple>

namespace terrainedit {
namespace {
namespace et = exact::terrain;
struct Copy {
    std::vector<ETile> tiles;
    EditSet set;
    explicit Copy( const EditSet& s ) : set{ {} } {
        tiles.reserve( s.tiles.size() );
        for ( const ETile* t : s.tiles ) { tiles.push_back( *t ); }
        for ( ETile& t : tiles ) { set.tiles.push_back( &t ); }
    }
};
struct Location { uint16_t tile; uint32_t vertex, pos; };
struct Cap { FitCap ref; std::array<uint32_t, 3> cls; uint32_t step; bool displaced; exact::Plane key; };
struct SpanData {
    std::array<uint32_t, 6> cls;
    int64_t det;
    std::array<exact::Plane, 5> keys;
    uint32_t numKeys;
};
using OrderPair = std::pair<uint32_t, uint32_t>;
struct Data {
    Classes classes;
    std::vector<et::FitPoint> points;
    std::vector<std::vector<Location>> locations;
    std::vector<Cap> caps;
    std::vector<std::vector<uint32_t>> neighbours, incidentSpans;
    std::vector<std::vector<OrderPair>> orders;
    std::vector<SpanData> spans;
};
KOut Refuse( uint32_t code ) {
    return { REFUSED, { { code, UINT16_MAX, UINT32_MAX, UINT8_MAX, 0, 0, 0, 0 } }, 0 };
}
void Unique( std::vector<uint32_t>* a ) {
    std::sort( a->begin(), a->end() );
    a->erase( std::unique( a->begin(), a->end() ), a->end() );
}
Data Build( const EditSet& s ) {
    Data d; BuildClasses( s, &d.classes );
    const uint32_t count = NumClasses( d.classes );
    d.points.resize( count ); d.locations.resize( count ); d.incidentSpans.resize( count ); d.orders.resize( count );
    std::vector<SampleIndex> indices( s.tiles.size() );
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) { BuildSampleIndex( *s.tiles[ti], &indices[ti] ); }
    for ( uint32_t k = 0; k < count; ++k ) {
        bool first = true;
        for ( uint32_t m = d.classes.first[k]; m < d.classes.first[k + 1]; ++m ) {
            const SRef r = d.classes.members[m]; const ETile& tile = *s.tiles[r.tile];
            uint32_t v = 0, p = 0;
            if ( !FindSample( indices[r.tile], r.sampleId, &v, &p ) ) { throw std::logic_error( "class sample" ); }
            const ESample& a = tile.vert[v][p];
            if ( first ) {
                const int64_t x = int64_t( tile.origin[0] ) + a.x, y = int64_t( tile.origin[1] ) + a.y;
                const int64_t z = int64_t( tile.origin[2] ) + a.z;
                if ( x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX || z < INT32_MIN || z > INT32_MAX ) {
                    throw std::invalid_argument( "map coordinate" );
                }
                d.points[k] = { int32_t( x ), int32_t( y ), int32_t( z ), 0,
                    uint8_t( x % tile.step != 0 || y % tile.step != 0 ) };
                first = false;
            }
            d.points[k].fixed |= uint8_t( ( a.flags & et::SAMPLE_PINNED ) != 0 );
            d.locations[k].push_back( { r.tile, v, p } );
        }
    }
    // This incidence index is SheetNeighbours' role-specific class edges,
    // lifted to caps. Two caps must share an entire edge, not just a vertex.
    using Edge = std::tuple<uint8_t, uint32_t, uint32_t>;
    std::map<Edge, std::vector<uint32_t>> edges;
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
        const ETile& tile = *s.tiles[ti];
        for ( uint32_t tr = 0; tr < tile.tri.size(); ++tr ) {
            if ( tile.colFlags[tr / 2] & et::COL_HOLE ) { continue; }
            for ( uint32_t pos = 0; pos < tile.tri[tr].size(); ++pos ) {
                const ESpan& span = tile.tri[tr][pos];
                SpanData sd{}; exact::Point points[6];
                const uint32_t si = uint32_t( d.spans.size() );
                for ( uint32_t k = 0; k < 6; ++k ) {
                    sd.cls[k] = ClassOfSample( s, d.classes, uint16_t( ti ), span.smp[k] );
                    if ( sd.cls[k] == NO_CLASS ) { throw std::logic_error( "span sample" ); }
                    const auto& point = d.points[sd.cls[k]];
                    points[k] = { point.x, point.y, point.z };
                    d.incidentSpans[sd.cls[k]].push_back( si );
                }
                sd.det = ( points[1].x - points[0].x ) * ( points[2].y - points[0].y ) -
                    ( points[1].y - points[0].y ) * ( points[2].x - points[0].x );
                if ( SpanPointKeys( points, sd.keys.data(), &sd.numKeys ) != exact::OK ) { throw std::invalid_argument( "span keys" ); }
                d.spans.push_back( sd );
                for ( uint8_t bottom : { uint8_t( 0 ), uint8_t( 1 ) } ) {
                    Cap cap{ { uint16_t( ti ), tr / 2, uint8_t( tr % 2 ), span.id, bottom }, {}, tile.step, false, sd.keys[bottom ? 1 : 0] };
                    for ( uint32_t j = 0; j < 3; ++j ) {
                        cap.cls[j] = ClassOfSample( s, d.classes, uint16_t( ti ), span.smp[( bottom ? 0 : 3 ) + j] );
                        if ( cap.cls[j] == NO_CLASS ) { throw std::logic_error( "cap sample" ); }
                        cap.displaced = cap.displaced || d.points[cap.cls[j]].displaced;
                    }
                    const uint32_t ci = uint32_t( d.caps.size() ); d.caps.push_back( cap );
                    for ( uint32_t j = 0; j < 3; ++j ) {
                        const uint32_t a = cap.cls[j], b = cap.cls[( j + 1 ) % 3];
                        edges[{ bottom, std::min( a, b ), std::max( a, b ) }].push_back( ci );
                    }
                }
            }
        }
    }
    d.neighbours.resize( d.caps.size() );
    for ( const auto& e : edges ) { for ( uint32_t a : e.second ) { for ( uint32_t b : e.second ) {
        if ( a != b ) { d.neighbours[a].push_back( b ); }
    } } }
    for ( auto& a : d.neighbours ) { Unique( &a ); }
    for ( auto& a : d.incidentSpans ) { Unique( &a ); }
    // Every distinct sample in a vertex list must remain strictly ordered,
    // including samples of unrelated stacked spans and retained samples.
    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
        for ( const auto& v : s.tiles[ti]->vert ) { for ( size_t i = 1; i < v.size(); ++i ) {
            const uint32_t a = ClassOfSample( s, d.classes, uint16_t( ti ), v[i - 1].id );
            const uint32_t b = ClassOfSample( s, d.classes, uint16_t( ti ), v[i].id );
            d.orders[a].emplace_back( a, b ); d.orders[b].emplace_back( a, b );
        } }
    }
    return d;
}
bool SameKey( const exact::Plane& a, const exact::Plane& b ) {
    return !PlaneLess{}( a, b ) && !PlaneLess{}( b, a );
}
std::vector<uint32_t> Affected( const Data& d, const std::vector<uint32_t>& moved ) {
    std::vector<uint32_t> spans;
    for ( uint32_t k : moved ) { spans.insert( spans.end(), d.incidentSpans[k].begin(), d.incidentSpans[k].end() ); }
    Unique( &spans ); return spans;
}
bool Constraints( const EditSet& s, const Data& d, const std::vector<int64_t>& z,
                  const std::vector<uint32_t>& moved, const std::vector<uint32_t>& spans ) {
    for ( uint32_t k : moved ) {
        if ( z[k] < -262143 || z[k] > 262143 ) { return false; }
        for ( const Location& p : d.locations[k] ) {
            const int64_t local = z[k] - s.tiles[p.tile]->origin[2];
            if ( local < INT16_MIN || local > INT16_MAX ) { return false; }
        }
        for ( const OrderPair& pair : d.orders[k] ) { if ( z[pair.first] >= z[pair.second] ) { return false; } }
    }
    for ( uint32_t si : spans ) {
        const SpanData& span = d.spans[si]; int64_t sum = 0, maximum = INT64_MIN;
        for ( uint32_t k = 0; k < 3; ++k ) {
            const int64_t h = z[span.cls[k + 3]] - z[span.cls[k]];
            if ( h < 0 || ( h == 0 && span.cls[k] != span.cls[k + 3] ) ) { return false; }
            sum += h; maximum = std::max( maximum, h );
        }
        // T2_validate.h:353-376. Coordinates fit input int16 and proposed
        // local int16; det*sum fits int64 by T2's bound (<2^51).
        if ( maximum < 4 || span.det * sum < 6 ) { return false; }
    }
    // Existing sample identity cannot change. Strict vertex order preserves
    // every nonzero inter-span gap, so no new all-three-vertices merge arises.
    return true;
}
using Delta = std::map<exact::Plane, int64_t, PlaneLess>;
struct Ledger {
    const LiveBudget* document;
    Delta overlay;
    Ledger( const EditSet& s, const Data& d, const LiveBudget* doc ) : document( doc ) {
        if ( document ) { for ( const ETile* tile : s.tiles ) {
            const auto* old = document->Contribution( tile->tileId );
            if ( old ) { for ( const auto& e : *old ) {
                if ( e.second > uint64_t( INT64_MAX ) ) { throw std::overflow_error( "plane count" ); }
                overlay[e.first] -= int64_t( e.second );
            } }
        } }
        for ( const auto& span : d.spans ) { for ( uint32_t k = 0; k < span.numKeys; ++k ) { ++overlay[span.keys[k]]; } }
    }
    int64_t Count( const exact::Plane& key ) const {
        uint64_t base = 0;
        if ( document ) { const auto i = document->Counts().find( key ); if ( i != document->Counts().end() ) { base = i->second; } }
        if ( base > uint64_t( INT64_MAX ) ) { throw std::overflow_error( "plane count" ); }
        const auto i = overlay.find( key ); return int64_t( base ) + ( i == overlay.end() ? 0 : i->second );
    }
    bool Rises( const Delta& delta ) const {
        int64_t change = 0;
        for ( const auto& e : delta ) {
            const int64_t before = Count( e.first ), after = before + e.second;
            if ( before < 0 || after < 0 ) { throw std::logic_error( "negative count" ); }
            change += int( after > 0 ) - int( before > 0 );
        }
        return change > 0;
    }
    void Apply( const Delta& delta ) { for ( const auto& e : delta ) { overlay[e.first] += e.second; } }
};
struct SpanUpdate { uint32_t span, count; std::array<exact::Plane, 5> keys; };
bool KeyChanges( const Data& d, const std::vector<int64_t>& z, const std::vector<uint32_t>& spans,
                 Delta* delta, std::vector<SpanUpdate>* updates ) {
    for ( uint32_t si : spans ) {
        const SpanData& old = d.spans[si]; exact::Point p[6];
        for ( uint32_t k = 0; k < 6; ++k ) {
            const uint32_t cls = old.cls[k]; p[k] = { d.points[cls].x, d.points[cls].y, z[cls] };
        }
        SpanUpdate next{ si, 0, {} };
        if ( SpanPointKeys( p, next.keys.data(), &next.count ) != exact::OK ) { return false; }
        for ( uint32_t k = 0; k < old.numKeys; ++k ) { --( *delta )[old.keys[k]]; }
        for ( uint32_t k = 0; k < next.count; ++k ) { ++( *delta )[next.keys[k]]; }
        updates->push_back( next );
    }
    return true;
}
void WriteZ( EditSet& s, const Data& d, const std::vector<int64_t>& z ) {
    for ( uint32_t k = 0; k < z.size(); ++k ) { for ( const Location& p : d.locations[k] ) {
        ETile& tile = *s.tiles[p.tile]; tile.vert[p.vertex][p.pos].z = int16_t( z[k] - tile.origin[2] );
    } }
    for ( ETile* tile : s.tiles ) { for ( auto& v : tile->vert ) {
        std::sort( v.begin(), v.end(), []( const ESample& a, const ESample& b ) { return std::tie( a.z, a.id ) < std::tie( b.z, b.id ); } );
    } }
}
uint32_t Changed( const Data& d, const std::vector<int64_t>& z ) {
    uint32_t count = 0;
    for ( uint32_t k = 0; k < z.size(); ++k ) { if ( z[k] != d.points[k].z ) { count += uint32_t( d.locations[k].size() ); } }
    return count;
}
void Grow( const EditSet& s, Data* data, const std::vector<uint32_t>& dirty, int32_t tau,
           const LiveBudget* document, std::vector<int64_t>* finalZ, FitOut* out ) {
    Data& d = *data; const size_t nc = d.caps.size();
    std::vector<bool> touched( d.points.size(), false ), direct( nc, false ), dissolved( nc, false ), retained( nc, false ), done( nc, false );
    for ( uint32_t k : dirty ) { touched[k] = true; }
    for ( size_t i = 0; i < nc; ++i ) {
        for ( uint32_t k : d.caps[i].cls ) { direct[i] = direct[i] || touched[k]; }
        bool existing = false;
        for ( uint32_t j : d.neighbours[i] ) { existing = existing || SameKey( d.caps[i].key, d.caps[j].key ); }
        retained[i] = existing && !direct[i];
    }
    dissolved = direct;
    for ( size_t i = 0; i < nc; ++i ) { if ( direct[i] ) { for ( uint32_t j : d.neighbours[i] ) { dissolved[j] = true; } } }
    for ( size_t i = 0; i < nc; ++i ) {
        if ( retained[i] ) { dissolved[i] = false; ++out->keptCaps; }
        if ( !dissolved[i] ) { for ( uint32_t k : d.caps[i].cls ) { d.points[k].fixed = 1; } }
    }
    // Keep existing components and recognize zero-move extensions into the
    // dissolved set. No retained component is refitted to another plane.
    std::vector<bool> visited( nc, false );
    for ( uint32_t seed = 0; seed < nc; ++seed ) {
        if ( !retained[seed] || visited[seed] || d.caps[seed].displaced ) { continue; }
        std::vector<uint32_t> queue{ seed }; visited[seed] = true; bool active = false;
        for ( size_t qi = 0; qi < queue.size(); ++qi ) {
            const uint32_t ci = queue[qi]; active = active || dissolved[ci];
            for ( uint32_t j : d.neighbours[ci] ) {
                if ( !visited[j] && d.caps[j].step == d.caps[seed].step && SameKey( d.caps[j].key, d.caps[seed].key ) ) {
                    visited[j] = true; queue.push_back( j );
                }
            }
        }
        if ( !active ) { continue; }
        // Partition a large component into connected, bounded BFS batches.
        std::set<uint32_t> remaining( queue.begin(), queue.end() );
        while ( !remaining.empty() ) {
            const uint32_t start = *remaining.begin(); std::vector<uint32_t> batch{ start }; remaining.erase( start );
            for ( size_t qi = 0; qi < batch.size(); ++qi ) {
                for ( uint32_t j : d.neighbours[batch[qi]] ) {
                    if ( batch.size() < FIT_MAX_REGION_CAPS && remaining.erase( j ) ) { batch.push_back( j ); }
                }
            }
            if ( batch.size() < 2 ) { continue; }
            FitRegion region{ d.caps[seed].key, {}, {} };
            for ( uint32_t ci : batch ) {
                done[ci] = true; region.caps.push_back( d.caps[ci].ref );
                for ( uint32_t k : d.caps[ci].cls ) { d.points[k].fixed = 1; }
            }
            out->regions.push_back( std::move( region ) );
        }
    }
    std::vector<int64_t> current;
    for ( const auto& p : d.points ) { current.push_back( p.z ); }
    Ledger ledger( s, d, document );
    for ( uint32_t seed = 0; seed < nc; ++seed ) {
        if ( !dissolved[seed] || done[seed] || d.caps[seed].displaced ) { continue; }
        std::vector<uint32_t> region, members, queue{ seed };
        std::vector<bool> seen( nc, false ); seen[seed] = true;
        std::vector<int64_t> accepted = current; exact::Plane key{};
        for ( size_t qi = 0; qi < queue.size() && region.size() < FIT_MAX_REGION_CAPS; ++qi ) {
            const uint32_t ci = queue[qi]; const Cap& cap = d.caps[ci];
            if ( done[ci] || !dissolved[ci] || cap.step != d.caps[seed].step ) { continue; }
            std::vector<uint32_t> next = members; next.insert( next.end(), cap.cls.begin(), cap.cls.end() ); Unique( &next );
            std::vector<et::FitPoint> points;
            for ( uint32_t k : next ) { auto p = d.points[k]; p.z = int32_t( current[k] ); points.push_back( p ); }
            std::vector<int32_t> z( points.size() ); std::vector<uint8_t> joined( points.size() ); exact::Plane trialKey{};
            ++out->trials;
            if ( et::FitPoints( points.data(), uint32_t( points.size() ), int32_t( cap.step ), tau,
                    z.data(), joined.data(), &trialKey, nullptr, 0 ) != exact::OK ) { continue; }
            bool all = true; std::vector<int64_t> proposed = current; std::vector<uint32_t> moved;
            for ( size_t i = 0; i < next.size(); ++i ) {
                const uint32_t k = next[i]; const int64_t delta = int64_t( z[i] ) - d.points[k].z;
                all = all && joined[i] && delta >= -tau && delta <= tau && ( !points[i].fixed || z[i] == points[i].z );
                proposed[k] = z[i]; if ( proposed[k] != current[k] ) { moved.push_back( k ); }
            }
            if ( !all ) { continue; }
            if ( !Constraints( s, d, proposed, moved, Affected( d, moved ) ) ) { ++out->constraintRejects; continue; }
            region.push_back( ci ); members.swap( next ); accepted.swap( proposed ); key = trialKey;
            for ( uint32_t other : d.neighbours[ci] ) { if ( !seen[other] ) { seen[other] = true; queue.push_back( other ); } }
        }
        if ( region.size() < 2 ) { continue; }
        std::vector<uint32_t> moved;
        for ( uint32_t k : members ) { if ( current[k] != accepted[k] ) { moved.push_back( k ); } }
        Delta delta; std::vector<SpanUpdate> updates;
        if ( !KeyChanges( d, accepted, Affected( d, moved ), &delta, &updates ) || ledger.Rises( delta ) ) {
            ++out->budgetRejects; continue;
        }
        ledger.Apply( delta );
        for ( const auto& u : updates ) { d.spans[u.span].keys = u.keys; d.spans[u.span].numKeys = u.count; }
        FitRegion result{ key, {}, {} };
        for ( uint32_t ci : region ) { done[ci] = true; result.caps.push_back( d.caps[ci].ref ); }
        for ( uint32_t k : members ) {
            if ( current[k] != accepted[k] ) { result.moves.push_back( { k, int32_t( current[k] ), int32_t( accepted[k] ) } ); }
            d.points[k].fixed = 1;
        }
        current.swap( accepted ); out->regions.push_back( std::move( result ) );
    }
    finalZ->swap( current );
}
} // namespace
std::vector<uint32_t> DirtyClasses( const EditSet& before, const EditSet& after ) {
    using ID = std::pair<uint32_t, uint32_t>;
    std::map<ID, int64_t> old;
    for ( const ETile* tile : before.tiles ) { for ( const auto& v : tile->vert ) { for ( const auto& p : v ) {
        old[{ tile->tileId, p.id }] = int64_t( tile->origin[2] ) + p.z;
    } } }
    Classes c; BuildClasses( after, &c ); std::vector<uint32_t> dirty;
    for ( size_t ti = 0; ti < after.tiles.size(); ++ti ) {
        const ETile& tile = *after.tiles[ti];
        for ( const auto& v : tile.vert ) { for ( const auto& p : v ) {
            const auto i = old.find( { tile.tileId, p.id } );
            if ( i == old.end() || i->second != int64_t( tile.origin[2] ) + p.z ) {
                dirty.push_back( ClassOfSample( after, c, uint16_t( ti ), p.id ) );
            }
        } }
    }
    Unique( &dirty ); return dirty;
}
KOut AutoFit( EditSet& s, const uint32_t* dirtyClasses, uint32_t n, int32_t tau, FitOut* out, const LiveBudget* document ) {
    if ( out ) { *out = FitOut{}; }
    if ( !out || ( n && !dirtyClasses ) || tau < 0 || tau > 255 || s.tiles.size() > UINT16_MAX ) { return Refuse( et::DIAG_RANGE ); }
    for ( size_t i = 0; i < s.tiles.size(); ++i ) {
        if ( !s.tiles[i] || ( i && s.tiles[i - 1]->tileId >= s.tiles[i]->tileId ) ||
             ( s.tiles[i]->step != 128 && s.tiles[i]->step != 256 ) || s.tiles[i]->tri.size() != s.tiles[i]->colFlags.size() * 2 ) {
            return Refuse( et::DIAG_CANONICAL );
        }
    }
    if ( !n ) { return { EXACT, {}, 0 }; }
    try {
        Data d = Build( s ); std::vector<uint32_t> dirty( dirtyClasses, dirtyClasses + n ); Unique( &dirty );
        if ( dirty.back() >= NumClasses( d.classes ) ) { return Refuse( et::DIAG_RANGE ); }
        FitOut result; std::vector<int64_t> z; Grow( s, &d, dirty, tau, document, &z, &result );
        std::vector<et::Diag> baseline;
        if ( Changed( d, z ) && ValidateSet( s, &baseline ) == UINT32_MAX ) { return Refuse( et::DIAG_CAPS ); }
        while ( Changed( d, z ) ) {
            Copy trial( s ); ++result.zApplyCalls;
            const bool authorized = ZApply( trial.set, d.classes, z, true ).outcome == EXACT;
            if ( authorized ) {
                // Preserve the exact edit image apart from Z: ZApply's GC copy
                // is a verdict, not permission to remove original orphan records.
                Copy candidate( s ); WriteZ( candidate.set, d, z ); std::vector<et::Diag> after, fresh;
                if ( ValidateSet( candidate.set, &after ) == UINT32_MAX ) { return Refuse( et::DIAG_CAPS ); }
                NewDiags( baseline, after, &fresh );
                if ( fresh.empty() ) {
                    for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) { *s.tiles[ti] = std::move( candidate.tiles[ti] ); }
                    const uint32_t changed = Changed( d, z ); *out = std::move( result ); return { EXACT, {}, changed };
                }
            }
            // Remove a suffix only: earlier count approvals remain sound. Any
            // trailing zero-move regions are discarded too, since their keys
            // may depend on the preceding moved region's shared samples.
            bool removedMovement = false;
            while ( !result.regions.empty() && !removedMovement ) {
                const auto& last = result.regions.back();
                for ( const auto& m : last.moves ) { z[m.cls] = m.beforeZ; removedMovement = true; }
                result.regions.pop_back(); ++result.gateRejects;
            }
            if ( !removedMovement ) { throw std::logic_error( "missing region rollback" ); }
        }
        *out = std::move( result ); return { EXACT, {}, 0 };
    } catch ( const std::bad_alloc& ) { return Refuse( et::DIAG_CAPS ); }
      catch ( const std::exception& ) { return Refuse( et::DIAG_CANONICAL ); }
}
} // namespace terrainedit
