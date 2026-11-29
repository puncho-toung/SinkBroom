#ifndef TERRAIN_BUDGET_H
#define TERRAIN_BUDGET_H

#include <map>
#include <vector>
#include "TerrainEdit.h"

namespace terrainedit {

struct PlaneLess {
    bool operator()( const exact::Plane& a, const exact::Plane& b ) const;
};
using PlaneCounts = std::map<exact::Plane, uint64_t, PlaneLess>;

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

class LiveBudget {
public:
    // Add rejects an already registered tile. Replace inserts or replaces a tile;
    // commit/undo/redo all use Replace on the touched tile images only.
    // Allocation/range failures leave the table and tile contributions unchanged.
    exact::Status Add( const exact::terrain::Tile& tile );
    exact::Status Add( const ETile& tile );
    exact::Status Replace( const exact::terrain::Tile& tile );
    exact::Status Replace( const ETile& tile );
    bool Remove( uint32_t tileId );
    void Clear();
    size_t UniquePlanes() const { return counts.size(); }
    const PlaneCounts& Counts() const { return counts; }
    size_t NumTiles() const { return tiles.size(); }
    // Null for an absent tile; valid until that tile is replaced/removed or Clear.
    // Read-only contribution permits hypothetical overlays without copying the map.
    const PlaneCounts* Contribution( uint32_t tileId ) const {
        const auto tile = tiles.find( tileId );
        return tile == tiles.end() ? nullptr : &tile->second;
    }
private:
    exact::Status Install( uint32_t tileId, const std::vector<exact::Plane>& keys, bool addOnly );
    PlaneCounts counts;
    std::map<uint32_t, PlaneCounts> tiles;
};

} // namespace terrainedit
#endif // TERRAIN_BUDGET_H
