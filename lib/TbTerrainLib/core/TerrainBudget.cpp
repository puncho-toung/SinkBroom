#include "TerrainBudget.h"

#include <limits>
#include <new>
#include <tuple>
#include <exact/ExactTerrain.h>

namespace terrainedit {
namespace {
namespace et = exact::terrain;

// T3_fold.h:139-168 FPrism: both caps and nonempty side hulls. On valid
// spans a side hull has positive area iff at least one endpoint has height.
// PlaneFromPoints supplies precisely TC2's canonical unoriented key.
exact::Status Keys( const exact::Point p[6], exact::Plane out[5], uint32_t* n ) {
    exact::Plane keys[5];
    exact::Status status = exact::PlaneFromPoints( p[3], p[4], p[5], &keys[0], nullptr );
    if ( status != exact::OK ) { return status; }
    status = exact::PlaneFromPoints( p[0], p[1], p[2], &keys[1], nullptr );
    if ( status != exact::OK ) { return status; }
    uint32_t count = 2;
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t j = ( k + 1 ) % 3;
        if ( p[k + 3].z == p[k].z && p[j + 3].z == p[j].z ) { continue; }
        // Choose the nonzero vertical edge; wedges with only one tall endpoint
        // still contribute their side. At a two-endpoint pinch it is omitted.
        const exact::Point& top = p[k + 3].z != p[k].z ? p[k + 3] : p[j + 3];
        status = exact::PlaneFromPoints( p[k], p[j], top, &keys[count], nullptr );
        if ( status != exact::OK ) { return status; }
        ++count;
    }
    for ( uint32_t k = 0; k < count; ++k ) { out[k] = keys[k]; }
    *n = count;
    return exact::OK;
}

exact::Status PackedKeys( const et::Tile& tile, uint32_t span, exact::Plane out[5], uint32_t* n ) {
    if ( span >= tile.numSpans || !tile.spans || !tile.samples ) { return exact::BADINPUT; }
    exact::Point p[6];
    for ( uint32_t k = 0; k < 6; ++k ) {
        const uint32_t sample = tile.spans[span].sample[k];
        if ( sample >= tile.numSamples ) { return exact::BADINPUT; }
        const et::Sample& s = tile.samples[sample];
        p[k] = { int64_t( tile.origin[0] ) + s.x, int64_t( tile.origin[1] ) + s.y, int64_t( tile.origin[2] ) + s.z };
    }
    return SpanPointKeys( p, out, n );
}
} // namespace

exact::Status SpanPointKeys( const exact::Point points[6], exact::Plane out[5], uint32_t* n ) {
    if ( !points || !out || !n ) { return exact::BADINPUT; }
    return Keys( points, out, n );
}

bool PlaneLess::operator()( const exact::Plane& a, const exact::Plane& b ) const {
    return std::tie( a.a, a.b, a.c, a.d ) < std::tie( b.a, b.b, b.c, b.d );
}

uint32_t SpanPlaneKeys( const et::Tile& tile, uint32_t span, exact::Plane out[5] ) {
    if ( !out || span >= tile.numSpans || ( tile.numCols && !tile.cols ) ) { return UINT32_MAX; }
    for ( uint32_t col = 0; col < tile.numCols; ++col ) {
        const et::Column& c = tile.cols[col];
        for ( uint32_t tri = 0; tri < 2; ++tri ) {
            if ( span < c.first[tri] || span >= uint32_t( c.first[tri] ) + c.count[tri] ) { continue; }
            if ( c.flags & et::COL_HOLE ) { return 0; }
            uint32_t n = 0;
            return PackedKeys( tile, span, out, &n ) == exact::OK ? n : UINT32_MAX;
        }
    }
    return 0;
}

exact::Status TilePlaneKeys( const et::Tile& tile, std::vector<exact::Plane>* out ) {
    if ( !out || ( tile.numCols && !tile.cols ) ) { return exact::BADINPUT; }
    try {
        std::vector<exact::Plane> keys;
        keys.reserve( size_t( tile.numSpans ) * 5 );
        for ( uint32_t col = 0; col < tile.numCols; ++col ) {
            const et::Column& c = tile.cols[col];
            if ( c.flags & et::COL_HOLE ) { continue; }
            for ( uint32_t tri = 0; tri < 2; ++tri ) {
                for ( uint32_t i = 0; i < c.count[tri]; ++i ) {
                    exact::Plane emitted[5]; uint32_t n = 0;
                    const exact::Status status = PackedKeys( tile, uint32_t( c.first[tri] ) + i, emitted, &n );
                    if ( status != exact::OK ) { return status; }
                    keys.insert( keys.end(), emitted, emitted + n );
                }
            }
        }
        out->swap( keys );
        return exact::OK;
    } catch ( const std::bad_alloc& ) { return exact::CAPACITY; }
}

exact::Status TilePlaneKeys( const ETile& tile, std::vector<exact::Plane>* out ) {
    if ( !out || tile.tri.size() != tile.colFlags.size() * 2 ) { return exact::BADINPUT; }
    try {
        SampleIndex index; BuildSampleIndex( tile, &index );
        std::vector<exact::Plane> keys;
        for ( size_t tri = 0; tri < tile.tri.size(); ++tri ) {
            if ( tile.colFlags[tri / 2] & et::COL_HOLE ) { continue; }
            for ( const ESpan& span : tile.tri[tri] ) {
                exact::Point p[6];
                for ( uint32_t k = 0; k < 6; ++k ) {
                    uint32_t v = 0, pos = 0;
                    if ( !FindSample( index, span.smp[k], &v, &pos ) ) { return exact::BADINPUT; }
                    const ESample& s = tile.vert[v][pos];
                    p[k] = { int64_t( tile.origin[0] ) + s.x, int64_t( tile.origin[1] ) + s.y,
                        int64_t( tile.origin[2] ) + s.z };
                }
                exact::Plane emitted[5]; uint32_t n = 0;
                const exact::Status status = SpanPointKeys( p, emitted, &n );
                if ( status != exact::OK ) { return status; }
                keys.insert( keys.end(), emitted, emitted + n );
            }
        }
        out->swap( keys );
        return exact::OK;
    } catch ( const std::bad_alloc& ) { return exact::CAPACITY; }
}

exact::Status LiveBudget::Install( uint32_t tileId, const std::vector<exact::Plane>& keys, bool addOnly ) {
    auto tile = tiles.find( tileId );
    if ( addOnly && tile != tiles.end() ) { return exact::BADINPUT; }
    PlaneCounts next;
    bool insertedTile = false;
    try {
        for ( const exact::Plane& key : keys ) { ++next[key]; }
        for ( const auto& entry : next ) {
            const auto old = counts.find( entry.first );
            const uint64_t current = old == counts.end() ? 0 : old->second;
            const auto previous = tile == tiles.end() ? next.end() : tile->second.find( entry.first );
            const uint64_t removed = tile == tiles.end() || previous == tile->second.end() ? 0 : previous->second;
            if ( entry.second > std::numeric_limits<uint64_t>::max() - ( current - removed ) ) { return exact::OUT_OF_RANGE; }
        }
        // Do every allocation before decrementing any existing contribution.
        if ( tile == tiles.end() ) { tile = tiles.emplace( tileId, PlaneCounts{} ).first; insertedTile = true; }
        for ( const auto& entry : next ) { counts.emplace( entry.first, 0 ); }
    } catch ( const std::bad_alloc& ) {
        for ( const auto& entry : next ) {
            const auto key = counts.find( entry.first );
            if ( key != counts.end() && key->second == 0 ) { counts.erase( key ); }
        }
        if ( insertedTile ) { tiles.erase( tileId ); }
        return exact::CAPACITY;
    }
    for ( const auto& entry : tile->second ) { counts.find( entry.first )->second -= entry.second; }
    for ( const auto& entry : next ) { counts.find( entry.first )->second += entry.second; }
    tile->second.swap( next );
    for ( const auto& entry : next ) {
        const auto key = counts.find( entry.first );
        if ( key->second == 0 ) { counts.erase( key ); }
    }
    return exact::OK;
}

exact::Status LiveBudget::Add( const et::Tile& tile ) {
    std::vector<exact::Plane> keys; const exact::Status status = TilePlaneKeys( tile, &keys );
    return status == exact::OK ? Install( tile.tileId, keys, true ) : status;
}
exact::Status LiveBudget::Add( const ETile& tile ) {
    std::vector<exact::Plane> keys; const exact::Status status = TilePlaneKeys( tile, &keys );
    return status == exact::OK ? Install( tile.tileId, keys, true ) : status;
}
exact::Status LiveBudget::Replace( const et::Tile& tile ) {
    std::vector<exact::Plane> keys; const exact::Status status = TilePlaneKeys( tile, &keys );
    return status == exact::OK ? Install( tile.tileId, keys, false ) : status;
}
exact::Status LiveBudget::Replace( const ETile& tile ) {
    std::vector<exact::Plane> keys; const exact::Status status = TilePlaneKeys( tile, &keys );
    return status == exact::OK ? Install( tile.tileId, keys, false ) : status;
}

bool LiveBudget::Remove( uint32_t tileId ) {
    const auto tile = tiles.find( tileId );
    if ( tile == tiles.end() ) { return false; }
    for ( const auto& entry : tile->second ) {
        const auto key = counts.find( entry.first );
        key->second -= entry.second;
        if ( !key->second ) { counts.erase( key ); }
    }
    tiles.erase( tile );
    return true;
}
void LiveBudget::Clear() { counts.clear(); tiles.clear(); }

} // namespace terrainedit
