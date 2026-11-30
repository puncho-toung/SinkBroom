#ifndef TERRAIN_BUDGET_H
#define TERRAIN_BUDGET_H

#include <cstddef>
#include <functional>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>
#include "TerrainEdit.h"

namespace terrainedit {

struct PlaneLess {
    bool operator()( const exact::Plane& a, const exact::Plane& b ) const;
};
using PlaneCounts = std::map<exact::Plane, uint64_t, PlaneLess>;
// One key of a multiset with its multiplicity; a sorted vector of these is a tile's contribution.
struct PlaneCount { exact::Plane key; uint64_t count; };
using CountedKeys = std::vector<PlaneCount>;

// Pre-split, map-frame, unoriented keys in top/bottom/side order. Input is a
// Validate-accepted tile. A hole or unreferenced span emits zero keys. A malformed
// reference or unrepresentable key returns UINT32_MAX, leaving out untouched.
// No Fold, clipping, cell logic, visibility test, or custom validity judgment.
uint32_t SpanPlaneKeys( const exact::terrain::Tile& tile, uint32_t span, exact::Plane out[5] );
// Shared emission kernel for one existing non-HOLE, Validate-accepted span.
// points are map-frame bottom v0/v1/v2, then top v0/v1/v2. No Fold or Validate
// call is made. Keys and *n remain unchanged on failure, including null inputs.
exact::Status SpanPointKeys( const exact::Point points[6], exact::Plane out[5], uint32_t* n );
// The vector is a multiset: a shared key occurs once per emitting span face.
// Output is unchanged on failure. ETile uses its ID index, without packing.
exact::Status TilePlaneKeys( const exact::terrain::Tile& tile, std::vector<exact::Plane>* out );
exact::Status TilePlaneKeys( const ETile& tile, std::vector<exact::Plane>* out );
// TilePlaneKeys as a sorted list of unique keys with their multiplicities; reentrant, so a
// caller may count many tiles on many threads and hand the lists to LiveBudget::AddCounted.
exact::Status TileCountedKeys( const exact::terrain::Tile& tile, CountedKeys* out );

// The document's live unique-plane count (M3.5'). The table is one sorted array of unique keys
// with their counts (40 bytes a key) plus a small map of recent changes, folded into the array
// when it grows (review F6: the former map a tile plus a global map took about 100 MB at 2,048
// rough S2 tiles). By default each tile's contribution is kept as a sorted list. With a
// TileSource (the editor's document budget) none is kept: a registered tile's contribution is
// counted again from its image whenever it is needed, so the source must return, for a
// registered tileId, the image last passed to Add/Replace/AddCounted for it, unchanged and alive,
// until that tile is replaced or removed (including during the Replace or Remove call itself).
class LiveBudget {
public:
    using TileSource = std::function<const exact::terrain::Tile*( uint32_t tileId )>;

    LiveBudget();
    explicit LiveBudget( TileSource source );

    // Add rejects an already registered tile. Replace inserts or replaces a tile;
    // commit/undo/redo all use Replace on the touched tile images only.
    // Allocation/range failures leave the table and tile contributions unchanged.
    exact::Status Add( const exact::terrain::Tile& tile );
    exact::Status Add( const ETile& tile );
    exact::Status Replace( const exact::terrain::Tile& tile );
    exact::Status Replace( const ETile& tile );
    // Replace with the tile's keys already counted (TileCountedKeys of the same image).
    exact::Status ReplaceCounted( uint32_t tileId, CountedKeys counted );
    // Many tiles into a budget that holds no tile (the first sync of a document, or after every tile left): one sort,
    // no per-key map work; what the table and the overlay still hold is all zero then and is dropped first.
    // BADINPUT when the budget holds a tile or a tileId repeats.
    exact::Status AddCounted( std::vector<std::pair<uint32_t, CountedKeys>> tiles );
    bool Remove( uint32_t tileId );
    void Clear();
    size_t UniquePlanes() const { return unique; }
    // The live count of one key (0 when absent).
    uint64_t Count( const exact::Plane& key ) const;
    // A snapshot of the whole table, in key order (checks and tests).
    PlaneCounts Counts() const;
    size_t NumTiles() const { return tiles.size(); }
    bool Contains( uint32_t tileId ) const { return tiles.count( tileId ) != 0; }
    // The contribution of a registered tile (false for an absent one): read-only, it permits
    // hypothetical overlays without copying the table.
    bool Contribution( uint32_t tileId, PlaneCounts* out ) const;
    // Bytes the table and the kept contributions hold (approximate: the containers' payloads).
    size_t MemoryBytes() const;
    // Folds the recent changes into the sorted table now (Install does it when they grow).
    void Compact() { Fold(); }
private:
    exact::Status Install( uint32_t tileId, CountedKeys next, bool addOnly );
    bool OldContribution( uint32_t tileId, CountedKeys* out ) const;
    uint64_t TableCount( const exact::Plane& key ) const;
    void Fold();
    std::vector<PlaneCount> table;                          // sorted, unique, counts > 0
    std::map<exact::Plane, int64_t, PlaneLess> overlay;     // changes since the last Fold
    size_t unique = 0;
    TileSource source;
    std::unordered_map<uint32_t, CountedKeys> tiles;        // empty lists with a source
};

} // namespace terrainedit
#endif // TERRAIN_BUDGET_H
