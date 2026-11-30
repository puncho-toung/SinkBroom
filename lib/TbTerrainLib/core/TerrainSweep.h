#ifndef TERRAIN_SWEEP_H
#define TERRAIN_SWEEP_H
#include <cstdint>
#include <string>
#include <vector>
#include <exact/ExactTerrain.h>
#include "TerrainEdit.h"

namespace terrainedit {
struct Rat { int64_t p, q; }; // Reduced; q>0. Checked arithmetic failure is {0,0}.
struct EdgeSide { uint32_t n; const int32_t (*trace)[4]; const uint32_t* spanId; };
enum EdgeKind : uint8_t { EXPOSED_L, EXPOSED_R, APERTURE, BURIED };
struct EdgePiece { uint8_t kind; uint32_t spanL, spanR; uint8_t gapL, gapR, nv; Rat t[8], z[8]; };

// Preconditions: readable arrays; n<=254, unique non-UINT32_MAX ids per side;
// ordered disjoint affine spans, bot<=top at both ends; |map Z|<2^18.
// Every supporting-line crossing in [0,1] has reduced denominator <2^17.
// No clipping. Unbounded APERTURE regions are omitted (all-air yields zero).
// Unused span/gap fields are UINT32_MAX/255. Polygons are CCW, start at their
// lexicographically least (t,z), and are sorted by that vertex then full label.
// All same-label regions are convex intersections of strips, hence merged.
// Returns required count; writes min(count,cap). Null out is a count query.
// Invalid values return UINT32_MAX without writing. Pointer lengths are trusted.
uint32_t SweepEdge( const EdgeSide& L, const EdgeSide& R, EdgePiece* out, uint32_t cap );

Rat MakeRat( int64_t p, int64_t q );
Rat AddRat( Rat a, Rat b );
Rat SubRat( Rat a, Rat b );
Rat MulRat( Rat a, Rat b );
int CompareRat( Rat a, Rat b ); // Valid Rats only; no multiplication overflow.
struct RatVec3 { Rat x, y, z; };
// Exact signed shoelace summands. Their SUM is the area; individual terms can
// be negative. This representation remains exact when a single reduced Rat
// cannot hold the sum. Input must be a SweepEdge polygon, |dx|,|dy|<=1024.
void PolygonAreaTerms( const EdgePiece& piece, std::vector<Rat>* terms );
void VectorAreaTerms( const EdgePiece& piece, int32_t dx, int32_t dy, std::vector<RatVec3>* terms );
// Checked convenience reduction: q=0 if an intermediate/result exceeds int64.
Rat PolygonArea( const EdgePiece& piece );
// LEFT outward vector; negate for EXPOSED_R. No square roots on diagonal edges.
RatVec3 VectorArea( const EdgePiece& piece, int32_t dx, int32_t dy );

struct MeshTri { float p[3][3], n[3][3], uv[3][2]; uint8_t rgba[3][4]; uint16_t mat; uint32_t tileId, spanId; uint8_t role; };
// Editor domain: zero XY displacement, step=128/256, N*step=1024; neighbouring
// tiles have equal step. Signed tileId XY determines originXY; TC1 bounds are
// |originXY|<=130048, |originZ|<=131072. EditSet has <=65536 unique ascending
// tileIds; pointer storage is trusted. Per tile: <=65535 samples/spans, <=16
// spans/triangle, 1..255 lexical material tokens, valid role material indices,
// nonzero/non-sentinel unique sample/span IDs, and next IDs above live maxima.
// Storage dimensions, sample ordering, flags, span order, shared pinch IDs,
// minimum maximum-vertex thickness 4, merged full-cap touches, and pinned HOLE
// corners are checked. Unreferenced samples are allowed during editing.
// Engine material declarations/global publication rules are outside this core.
// Smoothing uses connected cap fans, equal world XYZ/equal-Z rank, and cuts at
// either cap's crease bit. Floating point is only final position/UV conversion
// and unit-normal normalization. BADINPUT leaves both output vectors unchanged.
exact::Status BuildPreview( const EditSet& s, uint16_t tile, std::vector<MeshTri>* tris, std::vector<EdgePiece>* apertures );
// BuildPreview's input check on one tile alone (the editor's preview keys, review F6): a set
// of tiles with ascending tileIds and equal steps passes it iff every member does.
bool PreviewTileValid( const ETile& tile );

// AAS reading: step >=0 && <maxStep, barrier >0 && <maxBarrier, fall abs<maxFall.
// The requested magnitude table is used; AAS's zero-fall-unlimited special case
// is deliberately absent. These are height classes, not AAS reach predictions.
enum BandKind : uint8_t { WALK, TWOWAY, ONEWAY_DOWN, NONE };
struct Band { uint16_t tile; uint32_t edge; Rat t0, t1; uint8_t kind; };
// Sky gaps have floors and participate; gap 0 has no floor and yields NONE.
// Includes unbounded air omitted from SweepEdge. Shared edges report once,
// lower tileId across tiles, lower triangle within a tile. Multilevel gap pairs
// may produce overlapping rows. Bands classify positive-length open interiors;
// the schema has no endpoint inclusion bits. At shared threshold endpoints use
// the larger kind, or evaluate the height table for isolated endpoint queries.
// Invalid input/threshold order clears out. worldspace does not imply clipping.
void Bands( const EditSet& s, uint16_t tile, uint32_t maxStep, uint32_t maxBarrier, uint32_t maxFall, std::vector<Band>* out );
} // namespace terrainedit
#endif
