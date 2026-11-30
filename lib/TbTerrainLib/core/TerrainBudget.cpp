#include "TerrainBudget.h"

#include <algorithm>
#include <limits>
#include <new>
#include <tuple>
#include <unordered_map>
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

namespace {
bool SameKey( const exact::Plane& a, const exact::Plane& b ) {
    return !PlaneLess{}( a, b ) && !PlaneLess{}( b, a );
}
// Sorts the multiset and counts each key.
void Aggregate( std::vector<exact::Plane>& keys, CountedKeys* out ) {
    std::sort( keys.begin(), keys.end(), PlaneLess{} );
    CountedKeys counted;
    for ( size_t i = 0; i < keys.size(); ) {
        size_t j = i + 1;
        while ( j < keys.size() && SameKey( keys[i], keys[j] ) ) { ++j; }
        counted.push_back( { keys[i], uint64_t( j - i ) } );
        i = j;
    }
    out->swap( counted );
}
bool EntryLess( const PlaneCount& a, const exact::Plane& key ) { return PlaneLess{}( a.key, key ); }
} // namespace

exact::Status TileCountedKeys( const et::Tile& tile, CountedKeys* out ) {
    if ( !out ) { return exact::BADINPUT; }
    try {
        std::vector<exact::Plane> keys;
        const exact::Status status = TilePlaneKeys( tile, &keys );
        if ( status != exact::OK ) { return status; }
        Aggregate( keys, out );
        return exact::OK;
    } catch ( const std::bad_alloc& ) { return exact::CAPACITY; }
}

LiveBudget::LiveBudget() = default;

LiveBudget::LiveBudget( TileSource tileSource ) : source( std::move( tileSource ) ) {}

uint64_t LiveBudget::TableCount( const exact::Plane& key ) const {
    const auto at = std::lower_bound( table.begin(), table.end(), key, EntryLess );
    return at != table.end() && SameKey( at->key, key ) ? at->count : 0;
}

uint64_t LiveBudget::Count( const exact::Plane& key ) const {
    const auto change = overlay.find( key );
    return uint64_t( int64_t( TableCount( key ) ) + ( change == overlay.end() ? 0 : change->second ) );
}

exact::Status LiveBudget::Install( uint32_t tileId, CountedKeys next, bool addOnly ) {
    const auto tile = tiles.find( tileId );
    if ( addOnly && tile != tiles.end() ) { return exact::BADINPUT; }
    bool insertedTile = false;
    std::vector<std::pair<exact::Plane, int64_t>> delta;
    try {
        CountedKeys recounted;
        const CountedKeys* old = nullptr;
        if ( tile != tiles.end() ) {
            if ( source ) {
                const auto* image = source( tileId );
                if ( !image || TileCountedKeys( *image, &recounted ) != exact::OK ) { return exact::BADINPUT; }
                old = &recounted;
            } else {
                old = &tile->second;
            }
        }
        // the change: the two sorted lists merged, old counts negative
        static const CountedKeys none;
        const CountedKeys& before = old ? *old : none;
        delta.reserve( before.size() + next.size() );
        size_t i = 0, j = 0;
        while ( i < before.size() || j < next.size() ) {
            if ( j == next.size() || ( i < before.size() && PlaneLess{}( before[i].key, next[j].key ) ) ) {
                delta.emplace_back( before[i].key, -int64_t( before[i].count ) ); ++i;
            } else if ( i == before.size() || PlaneLess{}( next[j].key, before[i].key ) ) {
                delta.emplace_back( next[j].key, int64_t( next[j].count ) ); ++j;
            } else {
                const int64_t d = int64_t( next[j].count ) - int64_t( before[i].count );
                if ( d ) { delta.emplace_back( next[j].key, d ); }
                ++i; ++j;
            }
        }
        for ( const auto& [key, d] : delta ) {
            const uint64_t current = Count( key );
            if ( d > 0 && uint64_t( d ) > std::numeric_limits<uint64_t>::max() - current ) { return exact::OUT_OF_RANGE; }
            if ( d < 0 && uint64_t( -d ) > current ) { return exact::BADINPUT; }
        }
        // every allocation before any count changes
        if ( tile == tiles.end() ) { tiles.emplace( tileId, CountedKeys{} ); insertedTile = true; }
        for ( const auto& [key, d] : delta ) { overlay.emplace( key, 0 ); }
    } catch ( const std::bad_alloc& ) {
        for ( const auto& [key, d] : delta ) {
            const auto change = overlay.find( key );
            if ( change != overlay.end() && change->second == 0 ) { overlay.erase( change ); }
        }
        if ( insertedTile ) { tiles.erase( tileId ); }
        return exact::CAPACITY;
    }
    for ( const auto& [key, d] : delta ) {
        const uint64_t before = Count( key ), after = uint64_t( int64_t( before ) + d );
        if ( !before && after ) { ++unique; } else if ( before && !after ) { --unique; }
        const auto change = overlay.find( key );
        change->second += d;
        if ( !change->second ) { overlay.erase( change ); }
    }
    tiles.find( tileId )->second = source ? CountedKeys{} : std::move( next );
    if ( overlay.size() > std::max<size_t>( 65536, table.size() / 8 ) ) { Fold(); }
    return exact::OK;
}

void LiveBudget::Fold() {
    try {
        std::vector<PlaneCount> folded;
        folded.reserve( table.size() + overlay.size() );
        auto change = overlay.begin();
        for ( const PlaneCount& entry : table ) {
            while ( change != overlay.end() && PlaneLess{}( change->first, entry.key ) ) {
                folded.push_back( { change->first, uint64_t( change->second ) } ); ++change;
            }
            if ( change != overlay.end() && SameKey( change->first, entry.key ) ) {
                const uint64_t count = uint64_t( int64_t( entry.count ) + change->second ); ++change;
                if ( count ) { folded.push_back( { entry.key, count } ); }
            } else {
                folded.push_back( entry );
            }
        }
        for ( ; change != overlay.end(); ++change ) { folded.push_back( { change->first, uint64_t( change->second ) } ); }
        folded.shrink_to_fit();
        table.swap( folded );
        overlay.clear();
    } catch ( const std::bad_alloc& ) {
        // the overlay stays as it is and is folded later
    }
}

exact::Status LiveBudget::Add( const et::Tile& tile ) {
    CountedKeys counted; const exact::Status status = TileCountedKeys( tile, &counted );
    return status == exact::OK ? Install( tile.tileId, std::move( counted ), true ) : status;
}
exact::Status LiveBudget::Add( const ETile& tile ) {
    try {
        std::vector<exact::Plane> keys; const exact::Status status = TilePlaneKeys( tile, &keys );
        if ( status != exact::OK ) { return status; }
        CountedKeys counted; Aggregate( keys, &counted );
        return Install( tile.tileId, std::move( counted ), true );
    } catch ( const std::bad_alloc& ) { return exact::CAPACITY; }
}
exact::Status LiveBudget::Replace( const et::Tile& tile ) {
    CountedKeys counted; const exact::Status status = TileCountedKeys( tile, &counted );
    return status == exact::OK ? Install( tile.tileId, std::move( counted ), false ) : status;
}
exact::Status LiveBudget::Replace( const ETile& tile ) {
    try {
        std::vector<exact::Plane> keys; const exact::Status status = TilePlaneKeys( tile, &keys );
        if ( status != exact::OK ) { return status; }
        CountedKeys counted; Aggregate( keys, &counted );
        return Install( tile.tileId, std::move( counted ), false );
    } catch ( const std::bad_alloc& ) { return exact::CAPACITY; }
}
exact::Status LiveBudget::ReplaceCounted( uint32_t tileId, CountedKeys counted ) {
    return Install( tileId, std::move( counted ), false );
}

exact::Status LiveBudget::AddCounted( std::vector<std::pair<uint32_t, CountedKeys>> added ) {
    // Fable w2 F1: a Remove leaves negative changes in the overlay until the next fold, so a budget whose tiles all left
    // still holds table entries; with no tile registered every count is zero: start from empty
    if ( !tiles.empty() ) { return exact::BADINPUT; }
    Clear();
    try {
        std::unordered_map<uint32_t, CountedKeys> registered;
        size_t total = 0;
        for ( const auto& [tileId, counted] : added ) {
            if ( !registered.emplace( tileId, CountedKeys{} ).second ) { return exact::BADINPUT; }
            total += counted.size();
        }
        std::vector<PlaneCount> all;
        all.reserve( total );
        for ( auto& [tileId, counted] : added ) {
            all.insert( all.end(), counted.begin(), counted.end() );
            if ( source ) { CountedKeys{}.swap( counted ); } else { registered[tileId] = std::move( counted ); }
        }
        std::sort( all.begin(), all.end(), []( const PlaneCount& a, const PlaneCount& b ) { return PlaneLess{}( a.key, b.key ); } );
        size_t out = 0;
        for ( size_t i = 0; i < all.size(); ) {
            uint64_t count = 0; size_t j = i;
            for ( ; j < all.size() && SameKey( all[i].key, all[j].key ); ++j ) {
                if ( all[j].count > std::numeric_limits<uint64_t>::max() - count ) { return exact::OUT_OF_RANGE; }
                count += all[j].count;
            }
            all[out++] = { all[i].key, count };
            i = j;
        }
        all.resize( out );
        all.shrink_to_fit();
        table.swap( all );
        tiles.swap( registered );
        unique = table.size();
        return exact::OK;
    } catch ( const std::bad_alloc& ) {
        Clear();
        return exact::CAPACITY;
    }
}

bool LiveBudget::Remove( uint32_t tileId ) {
    if ( tiles.find( tileId ) == tiles.end() ) { return false; }
    if ( Install( tileId, CountedKeys{}, false ) != exact::OK ) { return false; }
    tiles.erase( tileId );
    return true;
}

void LiveBudget::Clear() {
    std::vector<PlaneCount>{}.swap( table );
    overlay.clear();
    tiles.clear();
    unique = 0;
}

PlaneCounts LiveBudget::Counts() const {
    PlaneCounts out;
    for ( const PlaneCount& entry : table ) { out.emplace_hint( out.end(), entry.key, entry.count ); }
    for ( const auto& [key, d] : overlay ) {
        const auto at = out.find( key );
        if ( at == out.end() ) { out.emplace( key, uint64_t( d ) ); continue; }
        at->second = uint64_t( int64_t( at->second ) + d );
        if ( !at->second ) { out.erase( at ); }
    }
    return out;
}

bool LiveBudget::Contribution( uint32_t tileId, PlaneCounts* out ) const {
    const auto tile = tiles.find( tileId );
    if ( !out || tile == tiles.end() ) { return false; }
    CountedKeys recounted;
    const CountedKeys* counted = &tile->second;
    if ( source ) {
        const auto* image = source( tileId );
        if ( !image || TileCountedKeys( *image, &recounted ) != exact::OK ) { return false; }
        counted = &recounted;
    }
    out->clear();
    for ( const PlaneCount& entry : *counted ) { out->emplace_hint( out->end(), entry.key, entry.count ); }
    return true;
}

size_t LiveBudget::MemoryBytes() const {
    // a map node: three links and a colour beside the value, plus the allocator's header
    size_t bytes = table.capacity() * sizeof( PlaneCount ) + overlay.size() * ( sizeof( exact::Plane ) + sizeof( int64_t ) + 48 );
    for ( const auto& [tileId, counted] : tiles ) { bytes += counted.capacity() * sizeof( PlaneCount ) + sizeof( CountedKeys ) + 32; }
    return bytes;
}

} // namespace terrainedit
