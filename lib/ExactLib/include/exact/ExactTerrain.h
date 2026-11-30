// ExactTerrain.h -- assembled by neo/idlib/exact/tests/assemble_exact.py from parts/T0_decls.h, T1_codec.h, T2m_validate.h, T4_fit.h, T5_queries.h, T7_edit.h, XSplit.h, T3m_foldmap.h (plan rev R,
// WP2.1). Do not edit: edit the parts and reassemble. The engine copy is the master; sinkbroom vendors it byte for byte
// (TC8, G2). C++17, dependency-free; TUs that include it build with FP contraction off (TC2).
#ifndef EXACT_TERRAIN_H
#define EXACT_TERRAIN_H

#include "ExactCore.h"

// ExactTerrain part T0 -- declarations (WP2.0, plan rev R). Do not edit outside TC8's rule (a change after 2C-2 goes through
// the director).
//
// Source: M2.11's trimmed T0 (stages/2C-2/replan/astra-1/core/T0_decls.h) with the TC9 amendments of rev R section 2
// (FoldParams { xsplit }, FoldOut.numTiles, FoldBrush.tile = the stable tileId, FoldBrush.piece widened to uint16, TileIndex,
// BuildTileIndex, ValidateTile, FoldTile, FoldTileScratchBytes), plus the drafted declarations the kept parts T4 and T7 need
// (old T0: FitRegion, FitPoint, FitPoints, TileEdit, EditApprox, IntervalOp and the edits) and CR3-7's SpanPlaneKeys. Struck
// (rev R, R1/R4): ROLE_CLIP, FSF_CELLPLANE, CellFoldParams, the slab and verify fields, the face digests, the codes
// cellplane (13), edgecontact (19) and fancontact (20). Part conventions: see C0_decls.h.
// GetTerrainTile( i ) returns const exact::terrain::Tile*, valid for the idMapFile's lifetime: engine side
// (neo/idlib/MapTerrain.h), not in the core.
#ifndef EXACT_PART_T0_DECLS_H
#define EXACT_PART_T0_DECLS_H

#include <cstddef>
#include <cstdint>

namespace exact { namespace terrain {

// ---- TC9 ---------------------------------------------------------------------------------------------------------------
// FOLD_VERSION (TERRAIN_FOLD_VERSION, TC12 as amended): bumps on any change to fold output for some input, a flip of the
// terrain_xsplit default included. Compilers log it (.terrainlog) and fold it into the cache identity (2C README section 3).
constexpr uint32_t ROW_VERSION = 1, FOLD_VERSION = 1;            // TERRAIN_ROW_VERSION, TERRAIN_FOLD_VERSION
constexpr uint16_t MAT_CAULK = 0xFFFF;                             // set by the fold on buried sides only

// ---- SC2.1: TC3's records, field names and order exactly as TC3 spells them (2C-4's ExactShade.h compiles against them).
// Naturally aligned at the TC3 sizes; the codec serializes field by field, little-endian, never memcpy (TC3). Record bits
// outside TC3's named bits must be 0 (I1).
struct Column { uint16_t first[2]; uint8_t count[2]; uint8_t diagonal, flags; uint32_t generation, reserved; };   // 16 B
struct Span   { uint32_t id, generation; uint16_t sample[6], material[3], flags; int16_t lotag, hitag; };          // 32 B
struct Sample { uint32_t id, generation; int16_t x, y, z; uint8_t blend, flags; };                                // 16 B
static_assert( sizeof( Column ) == 16 && offsetof( Column, count ) == 4 && offsetof( Column, diagonal ) == 6 &&
               offsetof( Column, flags ) == 7 && offsetof( Column, generation ) == 8 && offsetof( Column, reserved ) == 12,
               "TC3 Column layout" );
static_assert( sizeof( Span ) == 32 && offsetof( Span, generation ) == 4 && offsetof( Span, sample ) == 8 &&
               offsetof( Span, material ) == 20 && offsetof( Span, flags ) == 26 && offsetof( Span, lotag ) == 28 &&
               offsetof( Span, hitag ) == 30, "TC3 Span layout" );
static_assert( sizeof( Sample ) == 16 && offsetof( Sample, generation ) == 4 && offsetof( Sample, x ) == 8 &&
               offsetof( Sample, y ) == 10 && offsetof( Sample, z ) == 12 && offsetof( Sample, blend ) == 14 &&
               offsetof( Sample, flags ) == 15, "TC3 Sample layout" );
constexpr uint8_t  COL_HOLE = 1, COL_DETACHED = 2, SAMPLE_PINNED = 1;
constexpr uint32_t TERRAIN_MAX_SPANS_PER_TRI = 16, TERRAIN_MAX_MATERIALS = 255, TERRAIN_ROW_CHUNK_BYTES = 750;
constexpr int32_t  TERRAIN_MIN_THICKNESS = 4, TERRAIN_MIN_VOLUME = 1, TERRAIN_MIN_ALTITUDE = 16;
#ifndef EXACT_TEST_MAX_DISPLACE
constexpr int32_t  TERRAIN_MAX_DISPLACE = 0;   // 2C-2b: 32, and 16 when step == 64 (TerrainMaxDisplace( step ))
#else
constexpr int32_t  TERRAIN_MAX_DISPLACE = EXACT_TEST_MAX_DISPLACE;   // WP2.0: the checks' override that SC2.1's #ifndef implies
#endif
constexpr int32_t TerrainMaxDisplace( int32_t step ) {
    return step >= 128 ? TERRAIN_MAX_DISPLACE : ( step == 64 ? TERRAIN_MAX_DISPLACE / 2 : 0 );
}
enum Role : uint8_t { ROLE_TOP = 0, ROLE_BOTTOM, ROLE_SIDE0, ROLE_SIDE1, ROLE_SIDE2, ROLE_INTERNAL };     // TC7 numbering
constexpr uint8_t FSF_BURIED = 1;                                          // FoldSide::flags (TC7 BURIED)
enum HeadroomResult : uint32_t { FITS = 0, NOFIT = 1, CREASE = 2 };        // TC9 Headroom's return
// TC4 codes as amended by rev R: 13 (cellplane), 19 (edgecontact) and 20 (fancontact) are retired and never reused.
enum DiagCode : uint32_t { DIAG_CANONICAL = 1, DIAG_VERTEX, DIAG_XY, DIAG_DISPLACE, DIAG_ORIENT, DIAG_ORDER, DIAG_PINCH, DIAG_MERGE,
    DIAG_THIN, DIAG_CAPS, DIAG_MATERIAL, DIAG_STEP, DIAG_NONCONFORMING = 14, DIAG_RANGE, DIAG_OVERFLOW, DIAG_VERSION, DIAG_DECODE };
// The TC4 word, for every printer (data only, so defined here; "unknown" for a code outside DiagCode).
inline const char* DiagWord( uint32_t code ) {
    static constexpr const char* const words[19] = { "unknown", "canonical", "vertex", "xy", "displace", "orient", "order", "pinch",
        "merge", "thin", "caps", "material", "step", "unknown", "nonconforming", "range", "overflow", "version", "decode" };
    return code < 19 ? words[code] : words[0];
}

// Terrain client bounds (TC1's table, map frame, worst case; outside them the terrain layer refuses with range or overflow):
//   map-frame point |X|, |Y| <= 2^17 + 2^10; |Z| < 2^18                         int64
//   triangle edge dx, dy <= s + 2D <= 320 < 2^9; dz <= 65,535 < 2^16             int64
//   cap normal n_x, n_y < 2^26; n_z < 2^19                                       int64
//   side normal (dy, -dx, 0) <= 320                                              int64
//   fitted plane through samples <= 8448 apart, before gcd: n_x, n_y < 2^31; n_z < 2^29 (reduced key obeys the cap bound)
//   d = a X + b Y + c Z (reduced key) < 2^45                                     int64
//   comparison of two rationals (cross-multiplied) < 2^93                        I128
//   6 x piece volume = (2 area) * sum thickness < 2^19 * 2^18                    int64
// TERRAIN_MAX_DISPLACE < s/2 (TC1), so a sample's vertex is ( round( x/s ), round( y/s ) ); x, y in [0, 1024]; terrain keys'
// triple coordinates stay < 2^19 (asserted by M2.2's check).

struct Tile { uint32_t tileId; int32_t origin[3]; uint16_t step, numMaterials; uint32_t numCols, numSpans, numSamples;
              const Column* cols; const Span* spans; const Sample* samples; const char* const* materials; const char* name; };
struct KeyValue { const char* key; const char* value; };
struct Writer   { void* user; void ( *put )( void* user, const char* key, const char* value ); };
// code = TC4 word as an enum (DiagCode). Fields per code (SC2.1): tileId always; spanId/sampleId the offending record or 0;
// generation that record's; (a, b) = (vertex index j(N+1)+i, span index in the triangle) for vertex order pinch merge thin;
// (actual, limit) for caps range displace thin(volume); (column, triangle) for canonical orient nonconforming;
// (byte offset, key index) for decode.
struct Diag     { uint32_t code; uint32_t tileId, spanId, sampleId, generation; int32_t a, b; };   // code = TC4 word as an enum
// From the map (worldspawn terrain_xsplit), never from a cvar, so dmap, runAAS and the game's cm fallback fold alike (TC7 as
// amended). xsplit 0 = stock at crossing traces (rev R section 4, the default); 1 = the X-split (WP2.10, M2.12): a
// triangle with an accepted crossing point on a face folds into pieces, every other triangle exactly as at 0. Any other
// value is BADINPUT. Only FoldTile folds at 1 (scratch: FoldTileScratchBytesX); Fold, the whole-map convenience, takes 0.
struct FoldParams { uint8_t xsplit; };
// table contains cap uint32 words: cap/4 origin buckets (X,Y,index), then
// cap/4 ID hash indices. cap is a power of two, at least max(8,8*n).
// UINT32_MAX marks unused indices; storing XY makes origin probes tile-local.
// The caller keeps tiles and table unchanged while using the index.
struct TileIndex { const Tile* tiles; uint32_t count; uint32_t* table; uint32_t cap; };
struct FoldSide  { uint32_t plane; int8_t orient; uint8_t role, flags; uint16_t material; Triple triple; };
// tile is the stable tileId, so records survive input-array permutations. piece is uint16 (TC7 as amended: the X-split
// reaches 874 pieces per span); 0 for every brush of the raw fold.
struct FoldBrush { uint32_t firstSide, numSides, tile, spanId, generation; uint16_t column; uint8_t tri; uint16_t piece; };
// x*: the X-split's totals (XStats summed over the triangles that split; all 0 at xsplit 0): active faces, crossing pairs
// (each face counted once from each of its two triangles), accepted and skipped points, pieces of split triangles.
struct FoldOut   { Plane* planes; uint32_t numPlanes, maxPlanes; FoldSide* sides; uint32_t numSides, maxSides;
                   FoldBrush* brushes; uint32_t numBrushes, maxBrushes; uint32_t numTiles;
                   uint32_t xFaces, xCrossings, xAccepted, xSkipped, xPieces; };
inline Status   RowCounts( const KeyValue* kv, uint32_t n, uint32_t* cols, uint32_t* spans, uint32_t* samples, uint32_t* materials );
inline Status   DecodeRows( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats );
inline Status   EncodeRows( const Tile& t, const Writer& w );           // TC5 keys, order and chunks
inline uint32_t RowsCrc( const KeyValue* kv, uint32_t n );
inline uint32_t Validate( const Tile* t, uint32_t n, const FoldParams& p, Diag* out, uint32_t maxOut );
inline size_t   FoldScratchBytes( const Tile* t, uint32_t n );
inline Status   Fold( const Tile* t, uint32_t n, const FoldParams& p, void* scratch, size_t bytes, FoldOut* out, Diag* d, uint32_t maxD, uint32_t* numD );
inline uint32_t WriteBrushText( const FoldOut& f, const Tile* t, char* buf, uint32_t cap );   // returns bytes needed
inline void     TileBounds( const Tile& t, const FoldParams& p, int32_t mins[3], int32_t maxs[3] );   // >= the fold's bounds
inline bool     IsFloor( const Plane& key, int orient, float minFloorCos );                          // EngineFloatPlane, then > minFloorCos
inline uint32_t Headroom( const Tile& t, uint32_t column, uint32_t tri, uint32_t span, int32_t halfWidth, int32_t height );   // FITS NOFIT CREASE
inline Status   BlendAt( const Tile& t, uint32_t spanId, uint8_t role, const RPoint& p, uint8_t* blend );                      // for 2C-4
inline Status   FitRegion( Tile* t, const uint32_t* caps, uint32_t numCaps, int32_t tolerance, int16_t* newZ, Diag* d, uint32_t maxD ); // caps: span << 1 | bottom

// FoldTile requires a successful BuildTileIndex and a map accepted by ValidateTile
// for every tile. It reads only this tile and the border spans of edge neighbours.
inline Status BuildTileIndex( const Tile* t, uint32_t n, uint32_t* table, uint32_t cap, TileIndex* out );
inline uint32_t ValidateTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, Diag* out, uint32_t maxOut );
inline size_t FoldTileScratchBytes( const Tile& t );
// FoldTile's scratch at xsplit 1: the plane table for max( 5 numSpans, maxKeys ) keys (pass out->maxPlanes), the X-split's
// per-triangle scratch and room for maxPieces pieces of one triangle. CAPACITY with no diagnostic asks for more of either.
inline size_t FoldTileScratchBytesX( const Tile& t, uint32_t maxPieces, uint32_t maxKeys );
inline Status FoldTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, const FoldParams& p,
                        void* scratch, size_t bytes, FoldOut* out, Diag* d, uint32_t maxD, uint32_t* numD );

// TC9 semantics as amended:
//  - IsFloor (director's log): n . invGravityDir > minFloorCos with n from EngineFloatPlane( CanonicalTriple( key, orient ) )
//    and invGravityDir = -Normalize( (0, 0, -1050) ) through the float replica (SC2.8). minFloorCos 0.6999999881 in aas.def.
//  - Headroom (director's log, SC2.8; drafted, no consumer until 2C-8's SC8.5): evaluated at the triangle's centroid (exact
//    rational): floor = top cap of span index `span` in the triangle, ceiling = bottom cap of span + 1 (none: +infinity);
//    m = g - f - H - r(|df/dx| + |df/dy| + |dg/dx| + |dg/dy|); m < 0: NOFIT; m >= 0 and every other triangle of the tile
//    whose closed footprint meets the open L-infinity box centroid +- r has a span with the same floor key whose next span has
//    the same ceiling key (or none when g is absent): FITS; else (a box crossing the tile edge included): CREASE.
//  - BlendAt (2C-4 CR-3, SC2.8): p on the face of span spanId in role TOP..SIDE2 (other roles, or p off the face: BADINPUT);
//    caps interpolate the three samples' blends barycentrically; a side interpolates along its edge, then linearly in Z between
//    the bottom and top lines; exact, rounded half up; a point on an edge uses that edge's two endpoints only.
//  - Validate (SC2.6, 2C-3 CR3-3, rev R R4): a wedge vertex (span.sample[k] == span.sample[k+3]) is legal while I6 holds;
//    equal heights as different samples are pinch; a point pinch (one shared sample between stacked spans) is legal; a
//    count-0 triangle outside a HOLE column is carved-through (legal, the fold emits nothing, neighbours' faces toward it
//    exposed); I7's material rule is the engine's decl test (solid contents, opaque), reported as material by the engine.
//  - Fold (rev R TC7 steps 1-3, 6-8; M2.11): one raw prism per (column, triangle, span); a side is BURIED (MAT_CAULK) iff the
//    opposite lattice spans cover it wholly, caps keep their role material; region-local per tile, planes interned in
//    emission order over tiles in ascending (origin Y, origin X); byte-identical for any worker count or tile-array order.
//  - FitRegion (SC2.9; director's reconciliation A0.6): the single-tile wrapper of FitPoints; fixed = PINNED only; caps with
//    a vertex left out stay unfitted; newZ tile-relative for every sample (unchanged outside the region).

// ---- 2C-2 additions accepted into TC9 (director's log) ------------------------------------------------------------------
// SC2.5: DecodeRows with the TC4 code its Status cannot carry (*d, may be null, filled on any failure).
inline Status   DecodeRowsDiag( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats,
                                Diag* d );
// M2.6: EncodeRows plus key 8; fit in 0..64 writes terrain_fit, fit < 0 writes no key 8 (EncodeRows = EncodeRowsEx( t, -1, w )).
inline Status   EncodeRowsEx( const Tile& t, int32_t fit, const Writer& w );
// SC2.8: IsFloor for another class's gravity vector; the bulk forms of BlendAt.
inline bool     IsFloorG( const Plane& key, int orient, float minFloorCos, const float gravity[3] );
inline uint32_t SpanIndexById( const Tile& t, uint32_t spanId );          // index into t.spans, 0xFFFFFFFF when no span has spanId
inline Status   BlendAtIndex( const Tile& t, uint32_t spanIndex, uint8_t role, const RPoint& p, uint8_t* blend );
// CR3-7 (2C-3): the keys FoldTile emits for span index `span` of t before any X-split, in emission order (top cap, bottom
// cap, each side with positive area); returns their count (2..5), 0 for a span no column references or one in a HOLE column,
// UINT32_MAX for a malformed reference or a key the core refuses (out unchanged then). planes( Fold ) at xsplit 0 = the union
// of SpanPlaneKeys over every span; at xsplit 1 the X-split's cut planes are added (WP2.10).
inline uint32_t SpanPlaneKeys( const Tile& t, uint32_t span, Plane out[5] );

// SC2.9 (2C-3 CR3-1): one exact integer plane z = z0 + ( gi (X - X0) + gj (Y - Y0) ) / step through points of several tiles,
// (X0, Y0) the smallest lattice vertex of the set. A non-displaced point always joins; a displaced point joins iff
// step | ( gi dx + gj dy ); a fixed point joins only with move 0. Objective, lexicographic: fewest displaced points left out,
// then max |move|, then sum |move|, then smallest (gi, gj, z0). Every joined move <= tolerance; none feasible: DEGENERATE with
// DIAG_RANGE diags (sample, needed move, tolerance). Idempotent. A candidate whose triple is out of range is rejected (R-S.3).
struct FitPoint { int32_t x, y, z; uint8_t fixed, displaced; };   // map frame; fixed = PINNED (A0.6: no cell-plane pin)
inline Status FitPoints( const FitPoint* pts, uint32_t n, int32_t step, int32_t tolerance, int32_t* newZ, uint8_t* joined, Plane* key,
                         Diag* d, uint32_t maxD );                // CR3-1: one exact integer plane through points of several tiles

// SC2.10 (Revision 3, rev R): array edits ("interval ops"; 2C-3 is a first-class client; T7's rules win over any editor-side
// reading). Atomic: a refusal leaves every live record, count and TileEdit field byte-identical; the candidate is built in
// the arrays' spare tail (callers size ~2x + 8 records; ApplyIntervalsEx needs each half of the spare tail to hold its largest
// intermediate state; CAPACITY otherwise, all-or-nothing, and the caller retries larger). strokeId >= 1; written records get
// generation = strokeId. Sample sharing: an equal endpoint of a span of this triangle, else the live sample at (vertex, z)
// (the stroke's first), else new. An order crossing is `order` naming the vertex. Validation is the plain map's, one tile.
// Statuses: BADINPUT (malformed call or tile, HOLE target, strokeId 0, an input Validate refuses), CAPACITY (does not fit;
// `caps` (needed, available)), NONCONFORMING (the result would break TC4), OK.
// Rev R (R4) struck the contact rules and the line-pinch-only rule, so no approximation is offered any more: EditApprox and
// the Ex forms' `p` and `approx` arguments are gone (round 2, the coordinator's ruling; 2C-3 plan A2).
struct TileEdit   { Tile* t; Column* cols; Span* spans; Sample* samples; uint32_t maxSpans, maxSamples, nextSpanId, nextSampleId; };
// One edit of a stroke (2C-3's CR3-4): span = the input span index it was derived from (carve < count, add <= count);
// add 0 = carve, 1 = add; material used by add only.
struct IntervalOp { uint32_t column, tri; uint8_t span, add; int16_t lo[3], hi[3]; uint16_t material[3]; };
inline Status CarveIntervalEx ( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], uint32_t strokeId,
                                Diag* d );
inline Status AddIntervalEx   ( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], const uint16_t material[3],
                                uint32_t strokeId, Diag* d );
inline Status PinchVertices   ( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask, uint32_t strokeId, Diag* d );
inline Status PinchVerticesEx ( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask, uint32_t strokeId,
                                Diag* d );
inline Status DetachColumnsEx ( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t strokeId, Diag* d );
inline Status CanonicalizeEx  ( TileEdit* e, Diag* d );
inline Status ApplyIntervalsEx( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t strokeId, Diag* d );
                                                                                     // CR3-4: a whole stroke, ops ascending
                                                                                     // (column, tri, span), validated once
// kept: CarveInterval, AddInterval, DetachColumns, Canonicalize = their Ex forms (DetachColumns and Canonicalize without d).
// PinchVertices replaces TC9's PinchVertex (PinchVertex( ..., vertex, ... ) = PinchVertices( ..., 1u << vertex, ... )).
inline Status CarveInterval( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], uint32_t strokeId, Diag* d );
inline Status AddInterval  ( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3], uint16_t material[3],
                             uint32_t strokeId, Diag* d );
inline Status DetachColumns( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t strokeId );
inline Status Canonicalize ( TileEdit* e );            // restores I1 (sort samples, merge duplicate (vertex, z), remap, prefix
                                                       // sums, drop orphans); idempotent

}} // namespace exact::terrain
#endif // EXACT_PART_T0_DECLS_H

#ifndef EXACT_PART_T1_CODEC_H
#define EXACT_PART_T1_CODEC_H

#include <cstdint>
#include <cstddef>

// M2.6 rows codec: fieldwise little-endian records, canonical decimals and tokens,
// fixed 750-byte base64 chunks, and zero pad bits give one spelling per payload.
// Inputs are readable NUL-terminated strings, stable throughout calls/callbacks;
// caller buffers have sufficient capacity and do not alias inputs or each other.
// Decoded Tile.materials[i] points into the caller's terrain_mat value. A token
// ends at ' ' or NUL: use detail::MaterialTokenLength; printing it with %s prints
// the rest of the list. Tile.name and tokens live as long as the caller's kv strings.
// DecodeRows writes no Tile, records, or material pointers unless it returns OK.
// With valid caller buffers, RowCounts returns OK iff DecodeRows would, and writes
// its four counts only on OK. EncodeRows/EncodeRowsEx call put only after all checks;
// put must consume/copy its temporary key/value strings during that call.
// Range failures return OUT_OF_RANGE; decode/version/canonical/material return
// BADINPUT. Caller errors return BADINPUT with decode Diag a = b = -1, tileId = 0.
// If supplied, Diag is untouched on OK; on failure spanId, sampleId, and generation are zero.
// Otherwise tileId comes from the last exact terrain_tile with valid int16 values,
// or is zero if none exists. All diagnostic a/b values saturate to int32.
// Diag (a,b): decode = (chunk byte offset or 0, key index; n for a missing key);
// version = (0, key index); range = (actual, violated limit); material = (first
// offending token offset, key index), or offset 16383 for exceeding the value cap.
// Canonical = (0, name key index), or (min(decoded, expected) bytes, last chunk index).
// Decode checks version first, then scans keys, checks required keys, parses values,
// and validates arrays in columns/spans/samples order; the first failure wins.
// Numeric tuple syntax precedes range checks. Record geometry is not validated;
// origin and step are limited only by their storage types. terrain_mat is capped
// at 16383 characters. Key-13 terrain_shade_<N|E|S|W> (optional chunk suffix) is
// accepted and skipped after codec keys. Other non-terrain keys may interleave.
// RowsCrc uses the last non-null value per exact name, with base keys in TC5 order:
// terrain_version, terrain_tile, terrain_origin, terrain_step, terrain_counts, terrain_mat;
// then cols/spans/samples chunks by ascending k. Only these keys are hashed, even on rejected rows.
// Round trips retain fit outside Tile and compare codec-owned rows; skipped keys need separate preservation.

namespace exact { namespace terrain { namespace detail {

inline constexpr uint32_t ROW_CHUNK_CHARS = 1000;
inline constexpr uint32_t ROW_MAT_VALUE_MAX = 16383;
inline constexpr const char* ROW_BASE_NAMES[] = { "", "classname", "name", "terrain_version",
    "terrain_tile", "terrain_origin", "terrain_step", "terrain_counts", "terrain_fit", "terrain_mat" };
inline constexpr const char* ROW_PREFIXES[] = { "terrain_cols_", "terrain_spans_", "terrain_samples_" };

inline bool RowEqual( const char* a, const char* b ) {
    if ( !a || !b ) { return a == b; }
    while ( *a && *a == *b ) { ++a; ++b; }
    return *a == *b;
}
inline size_t RowLength( const char* s ) { size_t n = 0; while ( s[n] ) { ++n; } return n; }
inline size_t RowBoundedLength( const char* s, size_t limit ) {
    size_t n = 0; while ( n < limit && s[n] ) { ++n; } return n;
}
inline const char* RowAfterPrefix( const char* s, const char* prefix ) {
    while ( *prefix ) { if ( *s++ != *prefix++ ) { return nullptr; } }
    return s;
}
inline int32_t RowClamp( uint64_t n ) { return n > 2147483647u ? 2147483647 : int32_t( n ); }
inline Status RowFailure( Diag* d, uint32_t tile, uint32_t code, int32_t a, int32_t b ) {
    if ( d ) { *d = Diag{ code, tile, 0, 0, 0, a, b }; }
    return code == DIAG_RANGE ? OUT_OF_RANGE : BADINPUT;
}
inline Status RowCallerFailure( Diag* d ) { return RowFailure( d, 0, DIAG_DECODE, -1, -1 ); }

// All material character classes live in this one constexpr predicate.
inline constexpr bool MaterialCharacter( unsigned char c, bool first ) {
    return ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) || c == '_' ||
        ( !first && ( ( c >= '0' && c <= '9' ) || c == '/' || c == '.' || c == '-' ) );
}
inline uint32_t MaterialTokenLength( const char* token ) {
    uint32_t n = 0;
    if ( token ) { while ( token[n] && token[n] != ' ' && n != UINT32_MAX ) { ++n; } }
    return n;
}
inline constexpr bool MaterialTokenValid( const char* token, uint32_t length ) {
    if ( !token || !length ) { return false; }
    for ( uint32_t i = 0; i < length; ++i ) {
        if ( !MaterialCharacter( static_cast<unsigned char>( token[i] ), i == 0 ) ) { return false; }
    }
    return true;
}

inline int RowBase64Digit( unsigned char c ) {
    if ( c >= 'A' && c <= 'Z' ) { return c - 'A'; }
    if ( c >= 'a' && c <= 'z' ) { return c - 'a' + 26; }
    if ( c >= '0' && c <= '9' ) { return c - '0' + 52; }
    return c == '+' ? 62 : ( c == '/' ? 63 : -1 );
}
inline Status Base64Encode( const uint8_t* bytes, size_t count, char* text, size_t capacity, size_t* chars ) {
    if ( !chars || !text || ( count && !bytes ) || count > ( SIZE_MAX / 4 ) * 3 ) { return BADINPUT; }
    const size_t length = ( count / 3 + ( count % 3 != 0 ) ) * 4;
    if ( capacity <= length ) { return BADINPUT; }
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t p = 0;
    for ( size_t i = 0; i < count; ) {
        const size_t left = count - i;
        const uint32_t a = bytes[i++];
        const uint32_t b = left > 1 ? bytes[i++] : 0;
        const uint32_t c = left > 2 ? bytes[i++] : 0;
        text[p++] = alphabet[a >> 2];
        text[p++] = alphabet[( ( a & 3 ) << 4 ) | ( b >> 4 )];
        text[p++] = left > 1 ? alphabet[( ( b & 15 ) << 2 ) | ( c >> 6 )] : '=';
        text[p++] = left > 2 ? alphabet[c & 63] : '=';
    }
    text[p] = 0; *chars = p; return OK;
}
inline bool RowBase64Length( const char* text, size_t chars, size_t* count ) {
    if ( ( chars && !text ) || chars % 4 ) { return false; }
    size_t result = 0;
    for ( size_t i = 0; i < chars; i += 4 ) {
        const int a = RowBase64Digit( static_cast<unsigned char>( text[i] ) );
        const int b = RowBase64Digit( static_cast<unsigned char>( text[i+1] ) );
        const int c = RowBase64Digit( static_cast<unsigned char>( text[i+2] ) );
        const int e = RowBase64Digit( static_cast<unsigned char>( text[i+3] ) );
        if ( a < 0 || b < 0 ) { return false; }
        if ( text[i+2] == '=' ) {
            if ( text[i+3] != '=' || i + 4 != chars || ( b & 15 ) ) { return false; }
            ++result;
        } else if ( text[i+3] == '=' ) {
            if ( c < 0 || i + 4 != chars || ( c & 3 ) ) { return false; }
            result += 2;
        } else {
            if ( c < 0 || e < 0 ) { return false; }
            result += 3;
        }
    }
    *count = result; return true;
}
inline Status Base64Decode( const char* text, size_t chars, uint8_t* bytes, size_t capacity, size_t* count ) {
    size_t length = 0;
    if ( !count || !RowBase64Length( text, chars, &length ) || capacity < length || ( length && !bytes ) ) {
        return BADINPUT;
    }
    size_t p = 0;
    for ( size_t i = 0; i < chars; i += 4 ) {
        const uint32_t a = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i] ) ) );
        const uint32_t b = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i+1] ) ) );
        bytes[p++] = uint8_t( ( a << 2 ) | ( b >> 4 ) );
        if ( text[i+2] != '=' ) {
            const uint32_t c = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i+2] ) ) );
            bytes[p++] = uint8_t( ( b << 4 ) | ( c >> 2 ) );
            if ( text[i+3] != '=' ) {
                const uint32_t e = uint32_t( RowBase64Digit( static_cast<unsigned char>( text[i+3] ) ) );
                bytes[p++] = uint8_t( ( c << 6 ) | e );
            }
        }
    }
    *count = length; return OK;
}

struct RowNumber { uint64_t magnitude; bool negative; };
inline bool RowNumbers( const char* s, uint32_t count, bool signedValues, RowNumber* out ) {
    if ( !s ) { return false; }
    for ( uint32_t i = 0; i < count; ++i ) {
        bool negative = false;
        if ( signedValues && *s == '-' ) { negative = true; ++s; }
        if ( *s < '0' || *s > '9' || ( negative && *s == '0' ) ) { return false; }
        const bool zero = *s == '0';
        uint64_t value = 0; uint32_t digits = 0;
        do {
            const uint32_t digit = uint32_t( *s++ - '0' );
            if ( digits < 20 && value <= ( UINT64_MAX - digit ) / 10 ) { value = value * 10 + digit; }
            else { value = UINT64_MAX; }
            if ( digits < 21 ) { ++digits; }
        } while ( *s >= '0' && *s <= '9' );
        if ( zero && digits != 1 ) { return false; }
        out[i] = RowNumber{ value, negative };
        if ( i + 1 == count ) { if ( *s ) { return false; } }
        else { if ( *s != ' ' ) { return false; } ++s; }
    }
    return true;
}
inline int32_t RowNumberClamp( RowNumber v ) {
    if ( !v.negative ) { return RowClamp( v.magnitude ); }
    return v.magnitude >= UINT64_C(2147483648) ? ( -2147483647 - 1 ) : -int32_t( v.magnitude );
}
inline bool RowInRange( RowNumber v, int64_t low, uint64_t high ) {
    return v.negative ? ( low < 0 && v.magnitude <= uint64_t( -low ) ) : v.magnitude <= high;
}
inline int32_t RowSigned16( uint32_t value ) { return value < 32768 ? int32_t( value ) : int32_t( value ) - 65536; }
inline char* RowUnsignedText( char* p, uint64_t value ) {
    char reverse[20]; uint32_t n = 0;
    do { reverse[n++] = char( '0' + value % 10 ); value /= 10; } while ( value );
    while ( n ) { *p++ = reverse[--n]; } *p = 0; return p;
}
inline char* RowSignedText( char* p, int32_t value ) {
    if ( value < 0 ) { *p++ = '-'; return RowUnsignedText( p, uint64_t( -int64_t( value ) ) ); }
    return RowUnsignedText( p, uint32_t( value ) );
}
inline char* RowCopyText( char* p, const char* s ) { while ( *s ) { *p++ = *s++; } *p = 0; return p; }
inline void RowName( uint32_t tile, char* name ) {
    char* p = RowCopyText( name, "terrain_x" );
    p = RowSignedText( p, RowSigned16( tile & 65535 ) ); p = RowCopyText( p, "_y" );
    RowSignedText( p, RowSigned16( tile >> 16 ) );
}
inline bool RowSuffix( const char* s, uint64_t* index ) {
    if ( !s || *s < '0' || *s > '9' ) { return false; }
    const bool zero = *s == '0'; uint32_t digits = 0; uint64_t k = 0;
    do { if ( ++digits > 10 ) { return false; } k = k * 10 + uint32_t( *s++ - '0' ); }
    while ( *s >= '0' && *s <= '9' );
    if ( *s || ( zero && digits != 1 ) ) { return false; } *index = k; return true;
}
inline int RowClass( const char* key, uint64_t* k ) {
    for ( int r = 1; r <= 9; ++r ) { if ( RowEqual( key, ROW_BASE_NAMES[r] ) ) { return r; } }
    for ( int a = 0; a < 3; ++a ) {
        if ( RowSuffix( RowAfterPrefix( key, ROW_PREFIXES[a] ), k ) ) { return 10 + a; }
    }
    const char* shade = RowAfterPrefix( key, "terrain_shade_" );
    if ( shade && ( *shade == 'N' || *shade == 'E' || *shade == 'S' || *shade == 'W' ) &&
        ( !shade[1] || ( shade[1] == '_' && RowSuffix( shade + 2, k ) ) ) ) { return 13; }
    static constexpr char terrain[] = "terrain_";
    for ( uint32_t i = 0; i < 8; ++i ) {
        unsigned char c = static_cast<unsigned char>( key[i] );
        if ( c >= 'A' && c <= 'Z' ) { c = static_cast<unsigned char>( c + ( 'a' - 'A' ) ); }
        if ( c != static_cast<unsigned char>( terrain[i] ) ) { return 0; }
    }
    return -1;
}
inline uint32_t RowProvenance( const KeyValue* kv, uint32_t n ) {
    uint32_t tile = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        RowNumber v[2];
        if ( RowEqual( kv[i].key, "terrain_tile" ) && RowNumbers( kv[i].value, 2, true, v ) &&
            RowInRange( v[0], -32768, 32767 ) && RowInRange( v[1], -32768, 32767 ) ) {
            tile = ( uint32_t( uint16_t( RowNumberClamp( v[1] ) ) ) << 16 ) | uint16_t( RowNumberClamp( v[0] ) );
        }
    }
    return tile;
}

struct RowGroup { uint32_t first, last, count; };
struct RowParsed { Tile tile; uint32_t base[10]; RowGroup group[3]; };
inline Status RowReadNumbers( const KeyValue* kv, uint32_t index, uint32_t count, bool signedValues,
    int64_t low, uint64_t high, RowNumber* values, uint32_t tile, Diag* d ) {
    if ( !RowNumbers( kv[index].value, count, signedValues, values ) ) {
        return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( index ) );
    }
    for ( uint32_t i = 0; i < count; ++i ) {
        if ( !RowInRange( values[i], low, high ) ) {
            return RowFailure( d, tile, DIAG_RANGE, RowNumberClamp( values[i] ),
                values[i].negative ? int32_t( low ) : RowClamp( high ) );
        }
    }
    return OK;
}
inline bool RowChunkMatch( const KeyValue& kv, const char* prefix, uint64_t* k ) {
    return kv.key && kv.value && RowSuffix( RowAfterPrefix( kv.key, prefix ), k );
}
inline Status RowValidateGroup( const KeyValue* kv, const RowGroup& g, const char* prefix, uint64_t expected,
    uint32_t countsIndex, uint32_t tile, Diag* d ) {
    const uint64_t need = expected / 750 + ( expected % 750 != 0 );
    if ( g.count < need ) { return RowFailure( d, tile, DIAG_DECODE, RowClamp( uint64_t( g.count ) * 750 ),
        RowClamp( g.count ? g.last : countsIndex ) ); }
    uint64_t length = 0;
    // Cardinality failures precede inspecting any base64, including an earlier bad chunk.
    if ( g.count > need ) {
        for ( uint32_t i = g.first; ; ++i ) {
            uint64_t k = 0;
            if ( RowChunkMatch( kv[i], prefix, &k ) && k == need ) {
                return RowFailure( d, tile, DIAG_DECODE, RowClamp( need * 750 ), RowClamp( i ) );
            }
            if ( i == g.last ) { break; }
        }
    }
    if ( g.count ) {
        for ( uint32_t i = g.first; ; ++i ) {
            uint64_t k = 0;
            if ( RowChunkMatch( kv[i], prefix, &k ) ) {
                const size_t chars = RowBoundedLength( kv[i].value, ROW_CHUNK_CHARS + 1 ); size_t bytes = 0;
                if ( chars < 4 || chars > ROW_CHUNK_CHARS ||
                    ( k + 1 < need && chars != ROW_CHUNK_CHARS ) ||
                    !RowBase64Length( kv[i].value, chars, &bytes ) || ( k + 1 < need && bytes != 750 ) ) {
                    return RowFailure( d, tile, DIAG_DECODE, RowClamp( k * 750 ), RowClamp( i ) );
                }
                length += bytes;
            }
            if ( i == g.last ) { break; }
        }
    }
    if ( length != expected ) { return RowFailure( d, tile, DIAG_CANONICAL,
        RowClamp( length < expected ? length : expected ), RowClamp( g.last ) ); }
    return OK;
}

inline Status RowValidate( const KeyValue* kv, uint32_t n, RowParsed* parsed, Diag* d ) {
    if ( !kv && n ) { return RowCallerFailure( d ); }
    const uint32_t tile = RowProvenance( kv, n );
    uint32_t lastVersion = n;
    for ( uint32_t i = 0; i < n; ++i ) { if ( RowEqual( kv[i].key, "terrain_version" ) ) { lastVersion = i; } }
    RowNumber numbers[3];
    if ( lastVersion != n && RowNumbers( kv[lastVersion].value, 1, false, numbers ) &&
        !RowEqual( kv[lastVersion].value, "1" ) ) {
        return RowFailure( d, tile, DIAG_VERSION, 0, RowClamp( lastVersion ) );
    }
    RowParsed p{};
    for ( uint32_t i = 0; i < 10; ++i ) { p.base[i] = n; }
    int previous = 0; uint64_t previousK = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( !kv[i].key || !kv[i].value ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( i ) ); }
        uint64_t k = 0; const int rank = RowClass( kv[i].key, &k );
        if ( rank < 0 ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( i ) ); }
        if ( !rank ) { continue; }
        if ( ( rank <= 9 && p.base[rank] != n ) || rank < previous ||
            ( rank == previous && rank != 13 && ( rank <= 9 || k <= previousK ) ) ) {
            return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( i ) );
        }
        if ( rank <= 9 ) { p.base[rank] = i; }
        else if ( rank <= 12 ) {
            RowGroup& g = p.group[rank-10];
            if ( k != g.count ) { return RowFailure( d, tile, DIAG_DECODE, RowClamp( uint64_t( g.count ) * 750 ), RowClamp( i ) ); }
            if ( !g.count ) { g.first = i; } g.last = i; ++g.count;
        }
        previous = rank; previousK = k;
    }
    for ( uint32_t r = 1; r <= 9; ++r ) {
        if ( r != 8 && p.base[r] == n ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( n ) ); }
    }
    if ( !RowEqual( kv[p.base[1]].value, "func_terrain" ) ) {
        return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( p.base[1] ) );
    }
    if ( !RowEqual( kv[p.base[3]].value, "1" ) ) { return RowFailure( d, tile, DIAG_DECODE, 0, RowClamp( p.base[3] ) ); }
    Status status = RowReadNumbers( kv, p.base[4], 2, true, -32768, 32767, numbers, tile, d );
    if ( status != OK ) { return status; }
    p.tile.tileId = ( uint32_t( uint16_t( RowNumberClamp( numbers[1] ) ) ) << 16 ) | uint16_t( RowNumberClamp( numbers[0] ) );
    char name[40]; RowName( p.tile.tileId, name );
    if ( !RowEqual( name, kv[p.base[2]].value ) ) { return RowFailure( d, tile, DIAG_CANONICAL, 0, RowClamp( p.base[2] ) ); }
    p.tile.name = kv[p.base[2]].value;
    status = RowReadNumbers( kv, p.base[5], 3, true, -INT64_C(2147483648), 2147483647, numbers, tile, d );
    if ( status != OK ) { return status; }
    for ( uint32_t j = 0; j < 3; ++j ) { p.tile.origin[j] = RowNumberClamp( numbers[j] ); }
    status = RowReadNumbers( kv, p.base[6], 1, false, 0, 65535, numbers, tile, d );
    if ( status != OK ) { return status; } p.tile.step = uint16_t( numbers[0].magnitude );
    status = RowReadNumbers( kv, p.base[7], 3, false, 0, UINT32_MAX, numbers, tile, d );
    if ( status != OK ) { return status; }
    p.tile.numCols = uint32_t( numbers[0].magnitude ); p.tile.numSpans = uint32_t( numbers[1].magnitude );
    p.tile.numSamples = uint32_t( numbers[2].magnitude );
    if ( p.base[8] != n ) {
        status = RowReadNumbers( kv, p.base[8], 1, false, 0, 64, numbers, tile, d );
        if ( status != OK ) { return status; }
    }
    const char* mat = kv[p.base[9]].value;
    if ( RowBoundedLength( mat, ROW_MAT_VALUE_MAX + 1 ) > ROW_MAT_VALUE_MAX ) {
        return RowFailure( d, tile, DIAG_MATERIAL, ROW_MAT_VALUE_MAX, RowClamp( p.base[9] ) );
    }
    uint32_t offset = 0;
    for ( ;; ) {
        const uint32_t len = MaterialTokenLength( mat + offset );
        if ( p.tile.numMaterials == TERRAIN_MAX_MATERIALS || !MaterialTokenValid( mat + offset, len ) ) {
            return RowFailure( d, tile, DIAG_MATERIAL, int32_t( offset ), RowClamp( p.base[9] ) );
        }
        ++p.tile.numMaterials; offset += len;
        if ( !mat[offset] ) { break; } ++offset;
    }
    const uint64_t expected[3] = { uint64_t( p.tile.numCols ) * 16, uint64_t( p.tile.numSpans ) * 32,
        uint64_t( p.tile.numSamples ) * 16 };
    for ( uint32_t a = 0; a < 3; ++a ) {
        status = RowValidateGroup( kv, p.group[a], ROW_PREFIXES[a], expected[a], p.base[7], tile, d );
        if ( status != OK ) { return status; }
    }
    *parsed = p; return OK;
}

// Explicit field packing; no object representation or native byte order is read.
inline void RowPutLE( uint8_t* p, uint32_t value, uint32_t width ) {
    for ( uint32_t j = 0; j < width; ++j ) { p[j] = uint8_t( value >> ( 8 * j ) ); }
}
inline uint32_t RowGetLE( const uint8_t* p, uint32_t width ) {
    uint32_t value = 0; for ( uint32_t j = 0; j < width; ++j ) { value |= uint32_t( p[j] ) << ( 8 * j ); } return value;
}
inline void RowPack( const Column& c, uint8_t* p ) {
    RowPutLE( p, c.first[0], 2 ); RowPutLE( p+2, c.first[1], 2 );
    p[4] = c.count[0]; p[5] = c.count[1]; p[6] = c.diagonal; p[7] = c.flags;
    RowPutLE( p+8, c.generation, 4 ); RowPutLE( p+12, c.reserved, 4 );
}
inline void RowPack( const Span& s, uint8_t* p ) {
    RowPutLE( p, s.id, 4 ); RowPutLE( p+4, s.generation, 4 );
    for ( uint32_t j = 0; j < 6; ++j ) { RowPutLE( p+8+2*j, s.sample[j], 2 ); }
    for ( uint32_t j = 0; j < 3; ++j ) { RowPutLE( p+20+2*j, s.material[j], 2 ); }
    RowPutLE( p+26, s.flags, 2 ); RowPutLE( p+28, uint16_t( s.lotag ), 2 ); RowPutLE( p+30, uint16_t( s.hitag ), 2 );
}
inline void RowPack( const Sample& s, uint8_t* p ) {
    RowPutLE( p, s.id, 4 ); RowPutLE( p+4, s.generation, 4 );
    RowPutLE( p+8, uint16_t( s.x ), 2 ); RowPutLE( p+10, uint16_t( s.y ), 2 ); RowPutLE( p+12, uint16_t( s.z ), 2 );
    p[14] = s.blend; p[15] = s.flags;
}
inline void RowUnpack( const uint8_t* p, Column& c ) {
    c.first[0] = uint16_t( RowGetLE( p, 2 ) ); c.first[1] = uint16_t( RowGetLE( p+2, 2 ) );
    c.count[0] = p[4]; c.count[1] = p[5]; c.diagonal = p[6]; c.flags = p[7];
    c.generation = RowGetLE( p+8, 4 ); c.reserved = RowGetLE( p+12, 4 );
}
inline void RowUnpack( const uint8_t* p, Span& s ) {
    s.id = RowGetLE( p, 4 ); s.generation = RowGetLE( p+4, 4 );
    for ( uint32_t j = 0; j < 6; ++j ) { s.sample[j] = uint16_t( RowGetLE( p+8+2*j, 2 ) ); }
    for ( uint32_t j = 0; j < 3; ++j ) { s.material[j] = uint16_t( RowGetLE( p+20+2*j, 2 ) ); }
    s.flags = uint16_t( RowGetLE( p+26, 2 ) ); s.lotag = int16_t( RowSigned16( RowGetLE( p+28, 2 ) ) );
    s.hitag = int16_t( RowSigned16( RowGetLE( p+30, 2 ) ) );
}
inline void RowUnpack( const uint8_t* p, Sample& s ) {
    s.id = RowGetLE( p, 4 ); s.generation = RowGetLE( p+4, 4 );
    s.x = int16_t( RowSigned16( RowGetLE( p+8, 2 ) ) ); s.y = int16_t( RowSigned16( RowGetLE( p+10, 2 ) ) );
    s.z = int16_t( RowSigned16( RowGetLE( p+12, 2 ) ) ); s.blend = p[14]; s.flags = p[15];
}

struct RowChunkWriter {
    const Writer& writer; const char* prefix; uint64_t index; uint32_t used; uint8_t bytes[750];
    inline void Flush() {
        if ( !used ) { return; }
        char text[ROW_CHUNK_CHARS+1], key[64]; size_t chars = 0;
        Base64Encode( bytes, used, text, sizeof( text ), &chars );
        RowUnsignedText( RowCopyText( key, prefix ), index++ ); writer.put( writer.user, key, text ); used = 0;
    }
    inline void Append( const uint8_t* data, size_t count ) {
        for ( size_t i = 0; i < count; ++i ) { bytes[used++] = data[i]; if ( used == 750 ) { Flush(); } }
    }
};
template< class Record > inline void RowEncodeRecords( const Record* records, uint32_t count, uint32_t size,
    const char* prefix, const Writer& w ) {
    RowChunkWriter chunks{ w, prefix, 0, 0, {} }; uint8_t record[32];
    for ( uint32_t i = 0; i < count; ++i ) { RowPack( records[i], record ); chunks.Append( record, size ); }
    chunks.Flush();
}
template< class Record > struct RowRecordSink {
    Record* records; uint32_t size, used, index; uint8_t record[32];
    inline void Append( const uint8_t* data, size_t count ) {
        for ( size_t i = 0; i < count; ++i ) {
            record[used++] = data[i];
            if ( used == size ) { RowUnpack( record, records[index++] ); used = 0; }
        }
    }
};
struct RowRawSink {
    uint8_t* bytes; size_t used;
    inline void Append( const uint8_t* data, size_t count ) {
        for ( size_t i = 0; i < count; ++i ) { bytes[used++] = data[i]; }
    }
};
template< class Sink > inline void RowDecodeGroup( const KeyValue* kv, const RowGroup& g, const char* prefix, Sink& sink ) {
    if ( !g.count ) { return; } uint8_t bytes[750];
    for ( uint32_t i = g.first; ; ++i ) {
        uint64_t k = 0;
        if ( RowChunkMatch( kv[i], prefix, &k ) ) {
            size_t length = 0; Base64Decode( kv[i].value, RowLength( kv[i].value ), bytes, sizeof( bytes ), &length );
            sink.Append( bytes, length );
        }
        if ( i == g.last ) { break; }
    }
}
// Raw helpers take only chunk rows, and an exact expected byte count on decode.
// Prefix length <= 43 leaves room for the chunk index and NUL. Raw encoding is
// bounded to UINT32_MAX rows, matching the decode helper's row-count domain.
inline Status EncodeRawChunks( const uint8_t* bytes, size_t count, const char* prefix, const Writer& w ) {
    if ( !w.put || !prefix || RowBoundedLength( prefix, 44 ) > 43 ||
        count > uint64_t( UINT32_MAX ) * 750 || ( count && !bytes ) ) { return BADINPUT; }
    RowChunkWriter chunks{ w, prefix, 0, 0, {} }; chunks.Append( bytes, count ); chunks.Flush(); return OK;
}
inline Status DecodeRawChunks( const KeyValue* kv, uint32_t n, const char* prefix, uint8_t* out, size_t bytes ) {
    if ( ( n && !kv ) || !prefix || ( bytes && !out ) ) { return BADINPUT; }
    RowGroup group{ 0, n ? n-1 : 0, n };
    for ( uint32_t i = 0; i < n; ++i ) {
        uint64_t k = 0; if ( !RowChunkMatch( kv[i], prefix, &k ) || k != i ) { return BADINPUT; }
    }
    const Status status = RowValidateGroup( kv, group, prefix, bytes, 0, 0, nullptr );
    if ( status != OK ) { return status; }
    RowRawSink sink{ out, 0 }; RowDecodeGroup( kv, group, prefix, sink ); return OK;
}

inline uint32_t RowHashPair( uint32_t crc, const KeyValue& kv ) {
    // Including the string terminators is exactly key,NUL,value,NUL.
    crc = Crc32( crc, kv.key, RowLength( kv.key ) + 1 );
    return Crc32( crc, kv.value, RowLength( kv.value ) + 1 );
}

} // namespace detail

inline Status RowCounts( const KeyValue* kv, uint32_t n, uint32_t* cols, uint32_t* spans, uint32_t* samples, uint32_t* materials ) {
    if ( !cols || !spans || !samples || !materials ) { return BADINPUT; }
    detail::RowParsed parsed{}; const Status status = detail::RowValidate( kv, n, &parsed, nullptr );
    if ( status != OK ) { return status; }
    *cols = parsed.tile.numCols; *spans = parsed.tile.numSpans; *samples = parsed.tile.numSamples;
    *materials = parsed.tile.numMaterials; return OK;
}
inline Status DecodeRowsDiag( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats,
    Diag* d ) {
    if ( !out || !mats || ( !kv && n ) ) { return detail::RowCallerFailure( d ); }
    detail::RowParsed p{}; const Status status = detail::RowValidate( kv, n, &p, d );
    if ( status != OK ) { return status; }
    if ( ( p.tile.numCols && !cols ) || ( p.tile.numSpans && !spans ) || ( p.tile.numSamples && !samples ) ) {
        return detail::RowCallerFailure( d );
    }
    detail::RowRecordSink<Column> c{ cols, 16, 0, 0, {} };
    detail::RowRecordSink<Span> s{ spans, 32, 0, 0, {} };
    detail::RowRecordSink<Sample> v{ samples, 16, 0, 0, {} };
    detail::RowDecodeGroup( kv, p.group[0], detail::ROW_PREFIXES[0], c );
    detail::RowDecodeGroup( kv, p.group[1], detail::ROW_PREFIXES[1], s );
    detail::RowDecodeGroup( kv, p.group[2], detail::ROW_PREFIXES[2], v );
    const char* token = kv[p.base[9]].value;
    for ( uint32_t i = 0; i < p.tile.numMaterials; ++i ) {
        mats[i] = token; token += detail::MaterialTokenLength( token ); if ( *token ) { ++token; }
    }
    p.tile.cols = cols; p.tile.spans = spans; p.tile.samples = samples; p.tile.materials = mats;
    *out = p.tile; return OK;
}
inline Status DecodeRows( const KeyValue* kv, uint32_t n, Tile* out, Column* cols, Span* spans, Sample* samples, const char** mats ) {
    return DecodeRowsDiag( kv, n, out, cols, spans, samples, mats, nullptr );
}
inline Status EncodeRowsEx( const Tile& t, int32_t fit, const Writer& w ) {
    if ( !w.put || fit > 64 || !t.numMaterials || t.numMaterials > TERRAIN_MAX_MATERIALS || !t.materials ||
        ( t.numCols && !t.cols ) || ( t.numSpans && !t.spans ) || ( t.numSamples && !t.samples ) ) { return BADINPUT; }
    char name[40]; detail::RowName( t.tileId, name );
    if ( t.name && !detail::RowEqual( name, t.name ) ) { return BADINPUT; }
    char material[detail::ROW_MAT_VALUE_MAX+1]; uint32_t used = 0;
    for ( uint32_t i = 0; i < t.numMaterials; ++i ) {
        const char* token = t.materials[i]; if ( !token ) { return BADINPUT; }
        uint32_t len = 0;
        while ( len <= detail::ROW_MAT_VALUE_MAX && token[len] && token[len] != ' ' ) { ++len; }
        if ( len > detail::ROW_MAT_VALUE_MAX || !detail::MaterialTokenValid( token, len ) ||
            uint64_t( used ) + len + ( i != 0 ) > detail::ROW_MAT_VALUE_MAX ) { return BADINPUT; }
        if ( i ) { material[used++] = ' '; }
        for ( uint32_t j = 0; j < len; ++j ) { material[used++] = token[j]; }
    }
    material[used] = 0;
    // No fallible operation below this line; Writer pointers live for each call only.
    w.put( w.user, "classname", "func_terrain" ); w.put( w.user, "name", name );
    w.put( w.user, "terrain_version", "1" );
    char value[64]; char* p = detail::RowSignedText( value, detail::RowSigned16( t.tileId & 65535 ) );
    *p++ = ' '; detail::RowSignedText( p, detail::RowSigned16( t.tileId >> 16 ) ); w.put( w.user, "terrain_tile", value );
    p = value;
    for ( uint32_t j = 0; j < 3; ++j ) { if ( j ) { *p++ = ' '; } p = detail::RowSignedText( p, t.origin[j] ); }
    w.put( w.user, "terrain_origin", value ); detail::RowUnsignedText( value, t.step ); w.put( w.user, "terrain_step", value );
    p = detail::RowUnsignedText( value, t.numCols ); *p++ = ' '; p = detail::RowUnsignedText( p, t.numSpans );
    *p++ = ' '; detail::RowUnsignedText( p, t.numSamples ); w.put( w.user, "terrain_counts", value );
    if ( fit >= 0 ) { detail::RowUnsignedText( value, uint32_t( fit ) ); w.put( w.user, "terrain_fit", value ); }
    w.put( w.user, "terrain_mat", material );
    detail::RowEncodeRecords( t.cols, t.numCols, 16, detail::ROW_PREFIXES[0], w );
    detail::RowEncodeRecords( t.spans, t.numSpans, 32, detail::ROW_PREFIXES[1], w );
    detail::RowEncodeRecords( t.samples, t.numSamples, 16, detail::ROW_PREFIXES[2], w ); return OK;
}
inline Status EncodeRows( const Tile& t, const Writer& w ) { return EncodeRowsEx( t, -1, w ); }

inline uint32_t RowsCrc( const KeyValue* kv, uint32_t n ) {
    if ( !kv || !n ) { return 0; }
    uint32_t crc = 0;
    static constexpr uint32_t yes[] = { 3, 4, 5, 6, 7, 9 };
    for ( uint32_t r : yes ) {
        uint32_t last = n;
        for ( uint32_t i = 0; i < n; ++i ) {
            if ( kv[i].key && kv[i].value && detail::RowEqual( kv[i].key, detail::ROW_BASE_NAMES[r] ) ) { last = i; }
        }
        if ( last != n ) { crc = detail::RowHashPair( crc, kv[last] ); }
    }
    for ( uint32_t a = 0; a < 3; ++a ) {
        bool ascending = true, seen = false; uint64_t previous = 0;
        for ( uint32_t i = 0; i < n; ++i ) {
            uint64_t k = 0;
            if ( detail::RowChunkMatch( kv[i], detail::ROW_PREFIXES[a], &k ) ) {
                if ( seen && k <= previous ) { ascending = false; break; } previous = k; seen = true;
            }
        }
        if ( ascending ) {
            for ( uint32_t i = 0; i < n; ++i ) {
                uint64_t k = 0;
                if ( detail::RowChunkMatch( kv[i], detail::ROW_PREFIXES[a], &k ) ) { crc = detail::RowHashPair( crc, kv[i] ); }
            }
        } else {
            // Repeated selection is reserved for nonascending/repeated chunk names.
            bool havePrevious = false; uint64_t lower = 0;
            for ( ;; ) {
                uint64_t best = UINT64_MAX; uint32_t last = n;
                for ( uint32_t i = 0; i < n; ++i ) {
                    uint64_t k = 0;
                    if ( detail::RowChunkMatch( kv[i], detail::ROW_PREFIXES[a], &k ) &&
                        ( !havePrevious || k > lower ) && k <= best ) { best = k; last = i; }
                }
                if ( last == n ) { break; } crc = detail::RowHashPair( crc, kv[last] ); lower = best; havePrevious = true;
            }
        }
    }
    return crc;
}

}} // namespace exact::terrain
#endif // EXACT_PART_T1_CODEC_H

// M2.11 validation: TC4 I1-I8/I11 only. No clipping or contact predicates.
// TileIndex stores the first caller index for each origin and ID, retaining
// duplicate diagnostics without a whole-map linear search.
#ifndef EXACT_PART_T2M_VALIDATE_H
#define EXACT_PART_T2M_VALIDATE_H
#include <cstdint>
#include <cstddef>

namespace exact { namespace terrain { namespace detail {
inline uint32_t MapHashWord( uint32_t v ) {
    v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; return v ^ ( v >> 16 );
}
inline uint32_t MapOriginHash( int32_t x, int32_t y ) {
    return MapHashWord( uint32_t( x ) ) ^ MapHashWord( uint32_t( y ) + 0x9e3779b9u );
}
inline bool MapIndexMatches( const TileIndex& ix, const Tile* t, uint32_t n ) {
    return ix.tiles == t && ix.count == n && ix.table && ix.cap >= 8 && !( ix.cap & ( ix.cap - 1 ) ) && n <= ix.cap / 8;
}
inline uint32_t MapFindTile( const TileIndex& ix, int64_t x, int64_t y ) {
    if ( !ix.table || ix.cap < 8 || x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX ) { return UINT32_MAX; }
    const uint32_t tileSlots = ix.cap / 4, mask = tileSlots - 1;
    uint32_t slot = MapOriginHash( int32_t( x ), int32_t( y ) ) & mask;
    for ( uint32_t tries = 0; tries < tileSlots; ++tries ) {
        const uint32_t i = ix.table[3 * slot + 2];
        if ( i == UINT32_MAX || i >= ix.count ) { return UINT32_MAX; }
        if ( ix.table[3 * slot] == uint32_t( x ) && ix.table[3 * slot + 1] == uint32_t( y ) ) { return i; }
        slot = ( slot + 1 ) & mask;
    }
    return UINT32_MAX;
}
inline uint32_t MapFindId( const TileIndex& ix, uint32_t id ) {
    if ( !ix.table || ix.cap < 8 ) { return UINT32_MAX; }
    const uint32_t tileSlots = ix.cap / 4, mask = tileSlots - 1;
    uint32_t slot = MapHashWord( id ) & mask;
    for ( uint32_t tries = 0; tries < tileSlots; ++tries ) {
        const uint32_t i = ix.table[3 * tileSlots + slot];
        if ( i == UINT32_MAX || i >= ix.count ) { return UINT32_MAX; }
        if ( ix.tiles[i].tileId == id ) { return i; }
        slot = ( slot + 1 ) & mask;
    }
    return UINT32_MAX;
}
template<class T, class Less> inline void MapSort( T* a, uint32_t n, const Less& less ) {
    const auto sift = [&]( uint32_t start, uint32_t end ) {
        uint32_t node = start;
        while ( node < end / 2 ) {
            uint32_t child = node * 2 + 1;
            if ( child + 1 < end && less( a[child], a[child + 1] ) ) { ++child; }
            if ( !less( a[node], a[child] ) ) { break; }
            const T tmp = a[node]; a[node] = a[child]; a[child] = tmp; node = child;
        }
    };
    for ( uint32_t i = n / 2; i; --i ) { sift( i - 1, n ); }
    for ( uint32_t end = n; end > 1; --end ) {
        const T tmp = a[0]; a[0] = a[end - 1]; a[end - 1] = tmp; sift( 0, end - 1 );
    }
}
// s > 0. C++ division truncates; adjust negative remainders to obtain floor.
inline int32_t I4VertexCoord( int32_t x, int32_t s, int32_t n ) {
    const int32_t shifted = x + s / 2;
    const int32_t rounded = shifted / s - ( shifted % s < 0 ? 1 : 0 );
    return rounded < 0 ? 0 : ( rounded > n ? n : rounded );
}

inline void I4Emit( const Diag& d, Diag* out, uint32_t maxOut, uint32_t* count ) {
    if ( *count < maxOut ) { out[*count] = d; }
    ++*count;
}

// A line-kept boundary with D < s/2 has gaps >= s-2D > 0 and fixed corners,
// hence maps the square boundary homeomorphically. Positive triangle determinants
// give degree +1 inside: no overlapping triangle interiors or fold-over, and the
// resulting piecewise-linear map is an embedding (with I3's single XY per vertex).
// For det > 0, altitude >= h iff det^2 >= h^2*|edge|^2 for every edge.
// In ONE vertex, det is affine and each edge norm convex, so det >= h*|edge|
// defines a convex set; intersections with the cap/line constraints stay convex.
// Joint fields need not be convex: det is bilinear. Always test actual integer
// coordinates below, including empty triangles; no convexity shortcut is used.
// Caller buffers obey T0's pointer/length rules: nonempty arrays are nonnull,
// as is out when maxOut > 0. I3 and span contents are Validate's responsibility.
inline uint32_t CheckI4( const Tile& t, int32_t step, int32_t maxDisplace, Diag* out, uint32_t maxOut ) {
    uint32_t count = 0;
    if ( ( step != 64 && step != 128 && step != 256 ) || step != t.step ) {
        I4Emit( Diag{ DIAG_STEP, t.tileId, 0, 0, 0, step, t.step }, out, maxOut, &count );
        return count;
    }
    const int32_t n = 1024 / step;
    if ( t.numCols != uint32_t( n * n ) ) {
        I4Emit( Diag{ DIAG_CANONICAL, t.tileId, 0, 0, 0, int32_t( t.numCols ), n * n }, out, maxOut, &count );
        return count;
    }
    if ( maxDisplace < 0 || 2 * int64_t( maxDisplace ) >= step ) {
        I4Emit( Diag{ DIAG_DISPLACE, t.tileId, 0, 0, 0, maxDisplace, step / 2 - 1 }, out, maxOut, &count );
        return count;
    }

    struct XY { int32_t x, y; };
    XY vertices[17 * 17];
    bool seen[17 * 17] = {};
    for ( int32_t j = 0; j <= n; ++j ) {
        for ( int32_t i = 0; i <= n; ++i ) {
            vertices[j * ( n + 1 ) + i] = XY{ i * step, j * step };
        }
    }
    for ( uint32_t k = 0; k < t.numSamples; ++k ) {
        const Sample& sample = t.samples[k];
        const int32_t i = I4VertexCoord( sample.x, step, n );
        const int32_t j = I4VertexCoord( sample.y, step, n );
        const int32_t dx = int32_t( sample.x ) - i * step;
        const int32_t dy = int32_t( sample.y ) - j * step;
        const int32_t ax = dx < 0 ? -dx : dx;
        const int32_t ay = dy < 0 ? -dy : dy;
        const int32_t limX = ( i == 0 || i == n ) ? 0 : maxDisplace;
        const int32_t limY = ( j == 0 || j == n ) ? 0 : maxDisplace;
        if ( ax > limX ) {
            I4Emit( Diag{ DIAG_DISPLACE, t.tileId, 0, sample.id, sample.generation, ax, limX }, out, maxOut, &count );
        } else if ( ay > limY ) {
            I4Emit( Diag{ DIAG_DISPLACE, t.tileId, 0, sample.id, sample.generation, ay, limY }, out, maxOut, &count );
        }
        const int32_t v = j * ( n + 1 ) + i;
        if ( !seen[v] ) {
            seen[v] = true;
            vertices[v] = XY{ sample.x, sample.y };
        }
    }

    for ( int32_t j = 0; j < n; ++j ) {
        for ( int32_t i = 0; i < n; ++i ) {
            const uint32_t c = uint32_t( j * n + i );
            const int32_t sw = j * ( n + 1 ) + i;
            const int32_t se = sw + 1, nw = sw + n + 1, ne = nw + 1;
            const bool diagonal = t.cols[c].diagonal != 0;
            const int32_t triVertices[2][3] = {
                { sw, se, diagonal ? nw : ne },
                { diagonal ? se : sw, ne, nw }
            };
            for ( int32_t tri = 0; tri < 2; ++tri ) {
                const XY p[3] = { vertices[triVertices[tri][0]], vertices[triVertices[tri][1]],
                                  vertices[triVertices[tri][2]] };
                const int64_t ux = int64_t( p[1].x ) - p[0].x;
                const int64_t uy = int64_t( p[1].y ) - p[0].y;
                const int64_t vx = int64_t( p[2].x ) - p[0].x;
                const int64_t vy = int64_t( p[2].y ) - p[0].y;
                const int64_t det = ux * vy - uy * vx; // < 2^33 for arbitrary int16 samples.
                bool bad = det <= 0;
                if ( !bad ) {
                    const I128 detSquared = exact::Mul( det, det );
                    for ( int32_t k = 0; k < 3; ++k ) {
                        const int64_t ex = int64_t( p[( k + 1 ) % 3].x ) - p[k].x;
                        const int64_t ey = int64_t( p[( k + 1 ) % 3].y ) - p[k].y;
                        const int64_t edgeSquared = ex * ex + ey * ey;
                        const int64_t h = TERRAIN_MIN_ALTITUDE;
                        if ( exact::Cmp( detSquared, exact::Mul( h * h, edgeSquared ) ) < 0 ) { bad = true; }
                    }
                }
                if ( bad ) {
                    I4Emit( Diag{ DIAG_ORIENT, t.tileId, 0, 0, t.cols[c].generation, int32_t( c ), tri }, out, maxOut, &count );
                }
            }
        }
    }
    return count;
}


inline int32_t TVSat( int64_t x ) { return x < INT32_MIN ? INT32_MIN : ( x > INT32_MAX ? INT32_MAX : int32_t( x ) ); }
inline int64_t TVAbs( int64_t x ) { return x < 0 ? -x : x; }
inline bool TVBit( const uint8_t* p, uint32_t i ) { return ( p[i >> 3] & ( 1u << ( i & 7 ) ) ) != 0; }
inline void TVSet( uint8_t* p, uint32_t i ) { p[i >> 3] |= uint8_t( 1u << ( i & 7 ) ); }
inline void TVClear( uint8_t* p, uint32_t i ) { p[i >> 3] &= uint8_t( ~( 1u << ( i & 7 ) ) ); }
struct TVSink {
    Diag* out; uint32_t cap, count; bool blocked;
    inline void Add( const Diag& d ) {
        if ( count < cap ) { out[count] = d; }
        if ( count != UINT32_MAX ) { ++count; }
        if ( d.code == DIAG_CANONICAL || d.code == DIAG_VERTEX || d.code == DIAG_XY ) { blocked = true; }
    }
};
inline Diag TVDiag( const Tile& t, uint32_t code, int64_t a = 0, int64_t b = 0,
                    const Span* s = nullptr, const Sample* v = nullptr ) {
    return Diag{ code, t.tileId, s ? s->id : 0, v ? v->id : 0,
        v ? v->generation : ( s ? s->generation : 0 ), TVSat( a ), TVSat( b ) };
}
inline uint32_t TVVertex( const Tile& t, const Sample& v ) {
    const int32_t n = 1024 / t.step;
    // Lattice indices <=16; product <=272.
    return uint32_t( I4VertexCoord( v.y, t.step, n ) * ( n + 1 ) + I4VertexCoord( v.x, t.step, n ) );
}
inline void TVTriangle( const Tile& t, uint32_t c, uint32_t tri, uint32_t v[3] ) {
    const uint32_t n = 1024 / t.step, sw = ( c / n ) * ( n + 1 ) + c % n;
    // n<=16, so this lattice-index product is <=272.
    if ( tri == 0 ) { v[0] = sw; v[1] = sw + 1; v[2] = sw + n + 1 + ( t.cols[c].diagonal == 0 ); }
    else { v[0] = sw + ( t.cols[c].diagonal != 0 ); v[1] = sw + n + 2; v[2] = sw + n + 1; }
}
inline bool TVSpanSafe( const Tile& t, const Span& s ) {
    for ( uint32_t k = 0; k < 6; ++k ) { if ( s.sample[k] >= t.numSamples ) { return false; } }
    return true;
}
struct TVId { uint32_t id, index; };
// Sort bounded leaves of an MSD radix tree. Each 32-bit record visits at most
// eight radix levels; an overflowing leaf has >2048 records. Re-reading a leaf
// costs a fixed sixteen-way radix factor, not a records-squared duplicate scan.
template<class Record> inline void TVIdLeaf( const Record* records, uint32_t n, uint32_t prefix,
                                            uint32_t mask, uint8_t* duplicate ) {
    TVId local[2048]; uint32_t used = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( ( records[i].id & mask ) == prefix ) { local[used++] = TVId{ records[i].id, i }; }
    }
    MapSort( local, used, []( const TVId& x, const TVId& y ) {
        return x.id < y.id || ( x.id == y.id && x.index < y.index );
    } );
    for ( uint32_t i = 1; i < used; ++i ) { if ( local[i].id == local[i - 1].id ) { TVSet( duplicate, local[i].index ); } }
}
template<class Record> inline void TVIds( const Record* records, uint32_t n, uint32_t prefix,
                                         uint32_t mask, int shift, uint8_t* duplicate ) {
    uint32_t used = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( ( records[i].id & mask ) == prefix && ++used > 2048 ) { break; }
    }
    if ( used > 2048 && shift >= 0 ) {
        const uint32_t nextMask = mask | ( 15u << shift );
        for ( uint32_t nibble = 0; nibble < 16; ++nibble ) {
            TVIds( records, n, prefix | ( nibble << shift ), nextMask, shift - 4, duplicate );
        }
    } else if ( used > 2048 ) {
        bool first = true;
        for ( uint32_t i = 0; i < n; ++i ) {
            if ( records[i].id != prefix ) { continue; }
            if ( first ) { first = false; } else { TVSet( duplicate, i ); }
        }
    } else if ( used ) { TVIdLeaf( records, n, prefix, mask, duplicate ); }
}

inline bool TVLocal( const Tile* tiles, uint32_t ti, TVSink* sink, const TileIndex& index ) {
    const Tile& t = tiles[ti]; sink->blocked = false;
    if ( t.step != 64 && t.step != 128 && t.step != 256 ) {
        sink->Add( TVDiag( t, DIAG_STEP, t.step, 128 ) ); return false;
    }
    const uint32_t n = 1024 / t.step;
    if ( t.step == 64 ) { sink->Add( TVDiag( t, DIAG_STEP, 64, 128 ) ); }
    // n*n <=256. Storage bounds are checked before dereferencing any array.
    const bool storage = t.numCols == n * n && ( !t.numCols || t.cols ) && ( !t.numSpans || t.spans ) &&
        ( !t.numSamples || t.samples ) && t.numSpans <= 65535 && t.numSamples <= 65535;
    if ( !storage ) { sink->Add( TVDiag( t, DIAG_CANONICAL, t.numCols, n * n ) ); }
    char name[40]; RowName( t.tileId, name );
    if ( !RowEqual( name, t.name ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL ) ); }
    const bool sameId = MapFindId( index, t.tileId ) < ti;
    const bool sameOrigin = MapFindTile( index, t.origin[0], t.origin[1] ) < ti;
    if ( sameId ) { sink->Add( TVDiag( t, DIAG_CANONICAL ) ); }
    if ( sameOrigin ) { sink->Add( TVDiag( t, DIAG_XY ) ); }
    for ( int axis = 0; axis < 3; ++axis ) {
        const int64_t x = t.origin[axis], limit = axis == 2 ? 131072 : 130048;
        if ( axis != 2 && x % 1024 ) { sink->Add( TVDiag( t, DIAG_RANGE, x, 1024 ) ); }
        if ( TVAbs( x ) > limit ) { sink->Add( TVDiag( t, DIAG_RANGE, x, limit ) ); }
    }
    bool badMaterial = t.numMaterials == 0 || t.numMaterials > 255 || !t.materials;
    if ( !badMaterial ) { for ( uint32_t i = 0; i < t.numMaterials; ++i ) {
        if ( !MaterialTokenValid( t.materials[i], MaterialTokenLength( t.materials[i] ) ) ) { badMaterial = true; }
    } }
    if ( badMaterial ) { sink->Add( TVDiag( t, DIAG_MATERIAL, t.numMaterials, 255 ) ); }
    if ( !storage ) { return false; }
    uint8_t referenced[8192] = {}, duplicate[8192] = {};
    for ( uint32_t i = 0; i < t.numSpans; ++i ) { for ( uint32_t k = 0; k < 6; ++k ) {
        const uint32_t v = t.spans[i].sample[k]; if ( v < t.numSamples ) { TVSet( referenced, v ); }
    } }
    TVIds( t.samples, t.numSamples, 0, 0, 28, duplicate );
    uint32_t first[289]; for ( uint32_t i = 0; i < 289; ++i ) { first[i] = UINT32_MAX; }
    uint32_t previous = 0;
    for ( uint32_t i = 0; i < t.numSamples; ++i ) {
        const Sample& v = t.samples[i]; const uint32_t vertex = TVVertex( t, v );
        if ( !v.id || TVBit( duplicate, i ) || ( v.flags & ~SAMPLE_PINNED ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, nullptr, &v ) ); }
        if ( i ) {
            const Sample& prev = t.samples[i - 1];
            // I1 with the 2C-2 review's m5: (vertex index, z) is unique, so sample identity equals sheet coordinates (a
            // stroke's own sample per (vertex, z, strokeId) is merged by Canonicalize, never left as a duplicate).
            if ( vertex < previous || ( vertex == previous && v.z <= prev.z ) ) {
                sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, nullptr, &v ) );
            }
        }
        previous = vertex;
        if ( first[vertex] == UINT32_MAX ) { first[vertex] = i; }
        else { const Sample& a = t.samples[first[vertex]]; if ( a.x != v.x || a.y != v.y ) { sink->Add( TVDiag( t, DIAG_XY, 0, 0, nullptr, &v ) ); } }
        const int32_t coord[3] = { v.x, v.y, v.z };
        for ( int axis = 0; axis < 3; ++axis ) {
            const int64_t value = int64_t( t.origin[axis] ) + coord[axis], limit = axis == 2 ? 262143 : 132096;
            if ( TVAbs( value ) > limit ) { sink->Add( TVDiag( t, DIAG_OVERFLOW, value, limit, nullptr, &v ) ); }
        }
        if ( !TVBit( referenced, i ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, nullptr, &v ) ); }
    }
    for ( uint32_t i = 0; i < 8192; ++i ) { duplicate[i] = 0; }
    TVIds( t.spans, t.numSpans, 0, 0, 28, duplicate );
    for ( uint32_t i = 0; i < t.numSpans; ++i ) {
        const Span& s = t.spans[i];
        if ( !s.id || TVBit( duplicate, i ) || ( s.flags & ~63u ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, &s ) ); }
        if ( !TVSpanSafe( t, s ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, &s ) ); }
        for ( uint32_t k = 0; k < 3; ++k ) { if ( s.material[k] >= t.numMaterials ) { sink->Add( TVDiag( t, DIAG_MATERIAL, s.material[k], t.numMaterials, &s ) ); } }
    }
    bool columnsBad = false; uint32_t prefix = 0;
    for ( uint32_t ci = 0; ci < t.numCols; ++ci ) {
        const Column& c = t.cols[ci]; const uint32_t before = sink->count;
        const auto columnDiag = [&]( uint32_t code, int64_t a, int64_t b ) {
            Diag d = TVDiag( t, code, a, b ); d.generation = c.generation; sink->Add( d );
        };
        if ( c.diagonal > 1 || ( c.flags & ~3u ) || c.reserved || ( ( c.flags & COL_DETACHED ) && !( c.flags & COL_HOLE ) ) ) {
            columnDiag( DIAG_CANONICAL, ci, 0 );
        }
        for ( uint32_t tri = 0; tri < 2; ++tri ) {
            if ( c.first[tri] != prefix ) { columnDiag( DIAG_CANONICAL, ci, tri ); }
            if ( c.count[tri] > 16 ) { columnDiag( DIAG_CAPS, c.count[tri], 16 ); }
            if ( uint32_t( c.first[tri] ) + c.count[tri] > t.numSpans ) { columnDiag( DIAG_CANONICAL, ci, tri ); }
            prefix += c.count[tri];
        }
        if ( c.flags & COL_HOLE ) {
            if ( c.count[0] || c.count[1] ) { columnDiag( DIAG_CANONICAL, ci, 0 ); }
            const uint32_t sw = ( ci / n ) * ( n + 1 ) + ci % n;
            for ( uint32_t i = 0; i < t.numSamples; ++i ) {
                const uint32_t v = TVVertex( t, t.samples[i] );
                if ( ( v == sw || v == sw + 1 || v == sw + n + 1 || v == sw + n + 2 ) && !( t.samples[i].flags & SAMPLE_PINNED ) ) {
                    sink->Add( TVDiag( t, DIAG_CANONICAL, ci, 0, nullptr, &t.samples[i] ) );
                }
            }
        }
        columnsBad = columnsBad || sink->count != before;
    }
    if ( prefix != t.numSpans ) {
        Diag d = TVDiag( t, DIAG_CANONICAL, n * n - 1, 1 ); d.generation = t.cols[t.numCols - 1].generation;
        sink->Add( d ); columnsBad = true;
    }
    for ( uint32_t ci = 0; ci < t.numCols; ++ci ) { const Column& c = t.cols[ci];
        if ( c.flags & COL_HOLE ) { continue; }
        for ( uint32_t tri = 0; tri < 2; ++tri ) {
            if ( uint32_t( c.first[tri] ) + c.count[tri] > t.numSpans ) { continue; }
            uint32_t vertices[3]; TVTriangle( t, ci, tri, vertices );
            for ( uint32_t si = 0; si < c.count[tri]; ++si ) {
                const Span& s = t.spans[c.first[tri] + si]; if ( !TVSpanSafe( t, s ) ) { continue; }
                const Span* prev = si ? &t.spans[c.first[tri] + si - 1] : nullptr;
                if ( prev && !TVSpanSafe( t, *prev ) ) { prev = nullptr; }
                for ( uint32_t k = 0; k < 3; ++k ) {
                    if ( TVVertex( t, t.samples[s.sample[k]] ) != vertices[k] || TVVertex( t, t.samples[s.sample[k + 3]] ) != vertices[k] ) {
                        sink->Add( TVDiag( t, DIAG_VERTEX, vertices[k], si, &s ) );
                    }
                }
                if ( prev ) {
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const int a = t.samples[s.sample[k]].z, b = t.samples[prev->sample[k]].z;
                        if ( a < b ) { sink->Add( TVDiag( t, DIAG_CANONICAL, ci, tri, &s ) ); break; }
                        if ( a > b ) { break; }
                    }
                }
                int64_t sum = 0, maximum = INT64_MIN;
                for ( uint32_t k = 0; k < 3; ++k ) {
                    const int64_t h = int64_t( t.samples[s.sample[k + 3]].z ) - t.samples[s.sample[k]].z;
                    sum += h; if ( h > maximum ) { maximum = h; }
                    if ( h < 0 ) { sink->Add( TVDiag( t, DIAG_ORDER, vertices[k], si, &s ) ); }
                    else if ( h == 0 && s.sample[k] != s.sample[k + 3] ) { sink->Add( TVDiag( t, DIAG_PINCH, vertices[k], si, &s ) ); }
                }
                if ( maximum < 4 ) { sink->Add( TVDiag( t, DIAG_THIN, vertices[0], si, &s ) ); }
                const Sample& a = t.samples[s.sample[0]], &b = t.samples[s.sample[1]], &v = t.samples[s.sample[2]];
                // Even unvalidated int16 differences are <2^16: det <2^33,
                // sum thickness <2^18 and det*sum <2^51 (valid TC1: <2^47).
                const int64_t det = ( int64_t( b.x ) - a.x ) * ( int64_t( v.y ) - a.y ) -
                    ( int64_t( b.y ) - a.y ) * ( int64_t( v.x ) - a.x );
                const int64_t volume = det * sum;
                if ( volume < 6 ) { sink->Add( TVDiag( t, DIAG_THIN, volume, 6, &s ) ); }
                if ( prev ) {
                    bool merge = true;
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const int32_t gap = int32_t( t.samples[s.sample[k]].z ) - t.samples[prev->sample[k + 3]].z;
                        if ( gap < 0 ) { sink->Add( TVDiag( t, DIAG_ORDER, vertices[k], si, &s ) ); }
                        else if ( gap == 0 && s.sample[k] != prev->sample[k + 3] ) { sink->Add( TVDiag( t, DIAG_PINCH, vertices[k], si, &s ) ); }
                        merge = merge && gap == 0 && s.sample[k] == prev->sample[k + 3];
                    }
                    if ( merge ) { sink->Add( TVDiag( t, DIAG_MERGE, vertices[0], si, &s ) ); }
                }

            }
        }
    }
    if ( t.step != 64 && !columnsBad ) {
        const uint32_t remain = sink->count < sink->cap ? sink->cap - sink->count : 0;
        const uint32_t count = CheckI4( t, t.step, TerrainMaxDisplace( t.step ), remain ? sink->out + sink->count : nullptr, remain );
        sink->count = count > UINT32_MAX - sink->count ? UINT32_MAX : sink->count + count;
    }
    return t.step != 64 && !columnsBad && !sink->blocked;
}

inline uint32_t TVFirstVertex( const Tile& t, uint32_t vertex ) {
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) { const uint32_t m = lo + ( hi - lo ) / 2; if ( TVVertex( t, t.samples[m] ) < vertex ) { lo = m + 1; } else { hi = m; } }
    return lo < t.numSamples && TVVertex( t, t.samples[lo] ) == vertex ? lo : UINT32_MAX;
}
inline int64_t TVCoord( const Tile& t, uint32_t vertex, int axis ) {
    const uint32_t n = 1024 / t.step;
    // Lattice index <=16 and step<=256, product <=1024.
    return int64_t( t.origin[axis] ) + ( axis == 0 ? vertex % ( n + 1 ) : vertex / ( n + 1 ) ) * t.step;
}
// Map-level XY checks include corners, since I3 covers every holding tile.
// FoldTile itself needs only the four edge neighbours. Neighbour sample access
// is range checked independently so malformed maps cannot escape validation.
inline bool TVBorderStorage( const Tile& t ) {
    return ( t.step == 128 || t.step == 256 ) && t.numSamples <= 65535 && ( !t.numSamples || t.samples );
}
inline void TVMapRules( const Tile* tiles, const TileIndex& ix, uint32_t i, TVSink* sink ) {
    const Tile& b = tiles[i]; const uint32_t bn = 1024 / b.step;
    uint32_t candidates[8], count = 0;
    for ( int32_t dy = -1; dy <= 1; ++dy ) { for ( int32_t dx = -1; dx <= 1; ++dx ) {
        if ( !dx && !dy ) { continue; }
        const uint32_t j = MapFindTile( ix, int64_t( b.origin[0] ) + 1024 * dx, int64_t( b.origin[1] ) + 1024 * dy );
        if ( j < i ) { candidates[count++] = j; }
    } }
    MapSort( candidates, count, []( uint32_t a, uint32_t bb ) { return a < bb; } );
    for ( uint32_t ci = 0; ci < count; ++ci ) {
        const Tile& a = tiles[candidates[ci]];
        if ( !TVBorderStorage( a ) ) { continue; }
        const uint32_t an = 1024 / a.step;
        for ( uint32_t vi = 0; vi < b.numSamples; ++vi ) {
            const Sample& v = b.samples[vi]; const uint32_t bv = TVVertex( b, v ), x = bv % ( bn + 1 ), y = bv / ( bn + 1 );
            if ( x != 0 && x != bn && y != 0 && y != bn ) { continue; }
            const int64_t dx = TVCoord( b, bv, 0 ) - a.origin[0], dy = TVCoord( b, bv, 1 ) - a.origin[1];
            if ( dx < 0 || dx > 1024 || dy < 0 || dy > 1024 || dx % a.step || dy % a.step ) { continue; }
            if ( dx != 0 && dx != 1024 && dy != 0 && dy != 1024 ) { continue; }
            const uint32_t av = uint32_t( dy / a.step ) * ( an + 1 ) + uint32_t( dx / a.step );
            const uint32_t ai = TVFirstVertex( a, av ); if ( ai == UINT32_MAX ) { continue; }
            const Sample& u = a.samples[ai];
            if ( int64_t( a.origin[0] ) + u.x != int64_t( b.origin[0] ) + v.x || int64_t( a.origin[1] ) + u.y != int64_t( b.origin[1] ) + v.y ) {
                sink->Add( TVDiag( b, DIAG_XY, 0, 0, nullptr, &v ) );
            }
        }
        const int64_t dx = TVAbs( int64_t( a.origin[0] ) - b.origin[0] ), dy = TVAbs( int64_t( a.origin[1] ) - b.origin[1] );
        if ( ( ( dx == 1024 && dy == 0 ) || ( dx == 0 && dy == 1024 ) ) && a.step != b.step ) {
            sink->Add( TVDiag( b, DIAG_STEP, b.step, a.step ) );
        }
    }
}
}}}
namespace exact { namespace terrain {
inline Status BuildTileIndex( const Tile* t, uint32_t n, uint32_t* table, uint32_t cap, TileIndex* out ) {
    if ( !out || ( !t && n ) || !table || cap < 8 || ( cap & ( cap - 1 ) ) ) { return BADINPUT; }
    if ( n > cap / 8 ) { return CAPACITY; }
    const uint32_t tileSlots = cap / 4, mask = tileSlots - 1;
    for ( uint32_t i = 0; i < cap; ++i ) { table[i] = UINT32_MAX; }
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t x = uint32_t( t[i].origin[0] ), y = uint32_t( t[i].origin[1] );
        uint32_t slot = detail::MapOriginHash( t[i].origin[0], t[i].origin[1] ) & mask;
        while ( table[3 * slot + 2] != UINT32_MAX ) {
            if ( table[3 * slot] == x && table[3 * slot + 1] == y ) { break; }
            slot = ( slot + 1 ) & mask;
        }
        if ( table[3 * slot + 2] == UINT32_MAX ) { table[3 * slot] = x; table[3 * slot + 1] = y; table[3 * slot + 2] = i; }
        slot = detail::MapHashWord( t[i].tileId ) & mask;
        while ( table[3 * tileSlots + slot] != UINT32_MAX && t[table[3 * tileSlots + slot]].tileId != t[i].tileId ) { slot = ( slot + 1 ) & mask; }
        if ( table[3 * tileSlots + slot] == UINT32_MAX ) { table[3 * tileSlots + slot] = i; }
    }
    *out = TileIndex{ t, n, table, cap }; return OK;
}
inline uint32_t ValidateTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, Diag* out, uint32_t maxOut ) {
    if ( !t || i >= n || ( !out && maxOut ) || !detail::MapIndexMatches( ix, t, n ) ) {
        if ( out && maxOut ) { out[0] = Diag{ DIAG_CANONICAL, 0, 0, 0, 0, 0, 0 }; } return 1;
    }
    detail::TVSink sink{ out, maxOut, 0, false };
    if ( detail::TVLocal( t, i, &sink, ix ) ) { detail::TVMapRules( t, ix, i, &sink ); }
    return sink.count;
}
inline uint32_t Validate( const Tile* t, uint32_t n, const FoldParams& p, Diag* out, uint32_t maxOut ) {
    if ( ( !t && n ) || ( !out && maxOut ) || p.xsplit > 1 || n > 4096 ) {
        if ( out && maxOut ) { out[0] = Diag{ n > 4096 ? DIAG_CAPS : DIAG_CANONICAL, 0, 0, 0, 0, 0, 0 }; } return 1;
    }
    uint32_t table[32768]; TileIndex ix{};
    if ( BuildTileIndex( t, n, table, 32768, &ix ) != OK ) { return 1; }
    uint32_t count = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t remain = count < maxOut ? maxOut - count : 0;
        const uint32_t found = ValidateTile( t, n, ix, i, remain ? out + count : nullptr, remain );
        count = found > UINT32_MAX - count ? UINT32_MAX : count + found;
    }
    return count;
}
}}
#endif // EXACT_PART_T2M_VALIDATE_H

// ExactTerrain part T4 -- exact integer region fitting (M2.5).
#ifndef EXACT_PART_T4_FIT_H
#define EXACT_PART_T4_FIT_H

#include <cstdint>
#include <cstddef>

namespace exact { namespace terrain {

namespace detail {
// From the shelved T6 (M2.9), verbatim: the fitter's displaced-point admission rule.
// The lattice terms gi*I + gj*J and z0 are integers. Reduce before multiplying:
// each product has magnitude < 2^62, and the sum of its residues is < 2^32.
constexpr bool FitAdmits( int64_t gi, int64_t gj, int32_t dx, int32_t dy, int32_t step ) {
    if ( step <= 0 ) { return false; }
    const int64_t s = step;
    const int64_t rx = ( ( gi % s ) * ( int64_t( dx ) % s ) ) % s;
    const int64_t ry = ( ( gj % s ) * ( int64_t( dy ) % s ) ) % s;
    return ( rx + ry ) % s == 0;
}
} // namespace detail

// Derivation and assumptions (P1--P11).
// Input/output arrays have their declared lengths and do not overlap each other
// or the input records. Only referenced region samples are points; a Tile need
// not otherwise be valid. Invalid pointers cannot be dereferenced or restored.
// Origins need not be checked here: the map-frame lattice, rather than a local
// clamped vertex number, defines rounding. Half-step offsets are rejected.
// A coordinate outside int32 in origin+sample has its diagnostic a saturated to
// int32: Diag cannot represent that invalid coordinate. Other range a's are exact.
//
// Write I=floor((x+s/2)/s), dx=x-sI (and J,dy). Admission is precisely
// s | gi*dx+gj*dy. On-lattice pairs sharing a row imply
//   ceil((dz-2*tau)/dI) <= gi <= floor((dz+2*tau)/dI),
// and columns similarly. Intersecting EVERY pair makes the box necessary and
// independent of order. Missing axes or more than 2^20 gradient pairs are bad
// input. An empty axis has no feasible gradient. The origin is (s*min I,s*min J).
//
// For one gradient put P=(gi*(x-X0)+gj*(y-Y0))/s and r=z-P at each joined point.
// Intersect [r-tau,r+tau], singleton {r} for fixed points, and the output-height
// bounds shifted by -P. On that interval max|z0-r| = max(z0-rmin,rmax-z0),
// so its minimum is at the clamped floor/ceil midpoint. Compare their sums and
// z0 to finish the tie. If a key is rejected, merging the decreasing and
// increasing z0 sequences around that midpoint visits EVERY remaining integer
// in (max move,sum move,z0) order. The first acceptable key is best for that
// gradient; comparison across gradients implements (L,max,sum,gi,gj,z0).
//
// For failure diagnostics let l=max(r-a), u=min(r+a), a=0 fixed, tau otherwise.
// Emax(z)=max(0,l-z,z-u); its minimum e=max(0,ceil((l-u)/2)) has integer interval
// [l-e,u+e]. Esum is the convex sum of distances to [r-a,r+a]. Its discrete
// derivative is the number of upper endpoints <=z minus lower endpoints >z.
// Two binary searches find its entire minimizer interval, then the midpoint
// rule minimizes max move, followed by sum move and z0. This proves P7 without
// a scratch array, a sampled z0 search, or a floating-point predicate.
//
// Arithmetic: validated |x|,|y|<=132096, |z|<=262143, 64<=s<=256,
// 0<=tau<=INT32_MAX. Pair numerators have magnitude <2^33, denominators <=4128;
// cross products and rational-midpoint numerators <2^48. A nonempty accepted
// axis has width <=2^20 and meets [-524286,524286], hence |g|<2^21. An empty
// axis's diagnostic midpoint is within that latter interval; emptiness implies
// tau<262143, so its other axis has width <2^20 and |g|<2^20. Thus |P|<2^35,
// |r|<2^36, and all interval, midpoint, slope-count, move and key arithmetic
// fits int64 (a loose bound on diagnostic moves is 2^39). Feasible sums are
// uint64 and <=n*tau<2^63. Diagnostic sums, unconstrained by tau, use I128
// (<2^71 for n<=2^32-1); they must not silently wrap a uint64 accumulator.
// Products of search widths are compared by division before multiplying.
//
// R-S.3 reachability: each axis has an on-lattice pair, which always joins.
// Any height-budget-feasible plane therefore has |gi|,|gj|<=524286, so its
// primitive normal norm is <2^20. A Gauss-reduced basis has angle sine >=sqrt(3)/2
// and shortest length >=1, hence both lengths <=2|n|/sqrt(3)<2^21. The foot has
// norm no larger than a joined point's norm (<2^19). Rounding its two basis
// coordinates and adding a basis vector bounds every triple point's norm by
// |foot|+1.5*(|u|+|v|)<2^23<2^24. Actual triple rejection is thus unreachable
// for feasible valid inputs here, but CanonicalTriple is still required and
// checked. EXACT_TEST_FIT_ACCEPT_KEY(key), when defined, may additionally reject
// keys to exercise the complete fallback path; it never bypasses that check.
//
// Idempotence is a GUARANTEE when the first fit has L=0 and tau<=255, not an
// unconditional per-instance iff. On its output the chosen plane has cost
// (0,0,0,...); a zero-move competitor agrees at every point, was feasible in
// the original box, and would already have won the original ties. New pair
// intervals are centered on the gradient and each axis has at most 4*tau+1
// integers, giving <=1021^2<2^20 candidates. For tau=300 this size guarantee
// fails; with points left out, a later fit may admit more points and change key.
// Changing X0,Y0 adds one gradient-dependent constant to every residual and
// feasible z0; it changes neither moves nor per-gradient z0 ordering.

namespace detail {

inline int64_t FitFloor( int64_t n, int64_t d ) { return n / d - ( n % d < 0 ? 1 : 0 ); }
inline int64_t FitCeil( int64_t n, int64_t d ) { return -FitFloor( -n, d ); }
inline int64_t FitAbs( int64_t x ) { return x < 0 ? -x : x; }
inline int64_t FitMin( int64_t a, int64_t b ) { return a < b ? a : b; }
inline int64_t FitMax( int64_t a, int64_t b ) { return a > b ? a : b; }
inline int64_t FitClamp( int64_t x, int64_t lo, int64_t hi ) { return x < lo ? lo : ( x > hi ? hi : x ); }
inline int32_t FitDiagInt( int64_t x ) {
    return x < INT32_MIN ? INT32_MIN : ( x > INT32_MAX ? INT32_MAX : static_cast<int32_t>( x ) );
}
inline void FitClearDiags( Diag* d, uint32_t maxD ) {
    if ( d ) { for ( uint32_t i = 0; i < maxD; ++i ) { d[i] = Diag{}; } }
}
struct FitNode { int64_t x, y, z; uint8_t fixed, displaced; };
struct FitLattice { int64_t i, j; int32_t dx, dy; };
inline FitLattice FitLocate( const FitNode& p, int32_t s ) {
    const int64_t i = FitFloor( p.x + s / 2, s ), j = FitFloor( p.y + s / 2, s );
    return { i, j, static_cast<int32_t>( p.x - i * s ), static_cast<int32_t>( p.y - j * s ) };
}
inline bool FitOnLattice( const FitLattice& p ) { return p.dx == 0 && p.dy == 0; }

struct FitPointSource {
    const FitPoint* pts; uint32_t first, end;
    inline bool active( uint32_t ) const { return true; }
    inline FitNode get( uint32_t k ) const {
        const FitPoint& p = pts[k]; return { p.x, p.y, p.z, p.fixed, p.displaced };
    }
    inline int64_t lowZ() const { return -262143; }
    inline int64_t highZ() const { return 262143; }
    inline Diag diag( uint32_t code, uint32_t k, int64_t a, int64_t b ) const {
        return { code, 0, 0, k, 0, FitDiagInt( a ), FitDiagInt( b ) };
    }
};
struct FitRegionSource {
    const Tile* tile; const int16_t* member; uint32_t first, end;
    inline bool active( uint32_t k ) const { return member[k] != 0; }
    inline FitNode get( uint32_t k ) const {
        const Sample& p = tile->samples[k];
        const int64_t x = int64_t( tile->origin[0] ) + p.x;
        const int64_t y = int64_t( tile->origin[1] ) + p.y;
        const int64_t z = int64_t( tile->origin[2] ) + p.z;
        // A0.6 (director's reconciliation 2026-11-06): only SAMPLE_PINNED pins; |x|, |y| or |z| = 4096 was a cell leftover.
        const bool fixed = ( p.flags & SAMPLE_PINNED ) != 0;
        // s is validated before this source is used; coordinates are int64.
        const int64_t s = tile->step;
        const bool displaced = x % s != 0 || y % s != 0;
        return { x, y, z, static_cast<uint8_t>( fixed ), static_cast<uint8_t>( displaced ) };
    }
    inline int64_t lowZ() const { return FitMax( -262143, int64_t( tile->origin[2] ) - 32768 ); }
    inline int64_t highZ() const { return FitMin( 262143, int64_t( tile->origin[2] ) + 32767 ); }
    inline Diag diag( uint32_t code, uint32_t k, int64_t a, int64_t b ) const {
        const bool point = k != UINT32_MAX;
        return { code, tile->tileId, 0, point ? tile->samples[k].id : 0,
                 point ? tile->samples[k].generation : 0, FitDiagInt( a ), FitDiagInt( b ) };
    }
};
struct FitAxis {
    bool set; int64_t ln, ld, hn, hd, lo, hi;
};
// F8 (wave 2): FitBound with the pair's own half-width sum; FitBound is the width 2 tau.
inline void FitBoundWidth( FitAxis* a, int64_t dz, int64_t delta, int64_t width ) {
    if ( delta < 0 ) { delta = -delta; dz = -dz; }
    const int64_t ln = dz - width, hn = dz + width;
    if ( !a->set || ln * a->ld > a->ln * delta ) { a->ln = ln; a->ld = delta; }
    if ( !a->set || hn * a->hd < a->hn * delta ) { a->hn = hn; a->hd = delta; }
    a->set = true;
    a->lo = FitCeil( a->ln, a->ld ); a->hi = FitFloor( a->hn, a->hd );
}
inline void FitBound( FitAxis* a, int64_t dz, int64_t delta, int64_t tau ) { FitBoundWidth( a, dz, delta, 2 * tau ); }
inline int64_t FitEmptyAxis( const FitAxis& a ) {
    return FitFloor( a.ln * a.hd + a.hn * a.ld + a.ld * a.hd, 2 * a.ld * a.hd );
}
struct FitGradient {
    uint32_t left; int64_t lo, hi, rmin, rmax, el, eu;
};
struct FitScore {
    bool valid; uint32_t left; int64_t emax, mmax; I128 esum, msum;
    int64_t gi, gj, z0; Plane key;
};
inline bool FitScoreLess( const FitScore& a, const FitScore& b, bool diagnosis ) {
    if ( !b.valid ) { return true; }
    if ( a.left != b.left ) { return a.left < b.left; }
    if ( diagnosis ) {
        if ( a.emax != b.emax ) { return a.emax < b.emax; }
        const int c = exact::Cmp( a.esum, b.esum ); if ( c ) { return c < 0; }
    }
    if ( a.mmax != b.mmax ) { return a.mmax < b.mmax; }
    const int c = exact::Cmp( a.msum, b.msum ); if ( c ) { return c < 0; }
    if ( a.gi != b.gi ) { return a.gi < b.gi; }
    if ( a.gj != b.gj ) { return a.gj < b.gj; }
    return a.z0 < b.z0;
}
// Called only on points FitSearch's displacement pass accepted, where a point that is not displaced has dx = dy = 0, which
// FitAdmits always admits (F8, wave 2: that case skips FitLocate and FitAdmits; same offset and residual).
inline bool FitResidual( const FitNode& p, int32_t s, int64_t x0, int64_t y0,
                         int64_t gi, int64_t gj, int64_t* r, int64_t* offset ) {
    if ( !p.displaced ) {
        *offset = ( gi * ( p.x - x0 ) + gj * ( p.y - y0 ) ) / s;
        *r = p.z - *offset;
        return true;
    }
    const FitLattice lattice = FitLocate( p, s );
    if ( !FitAdmits( gi, gj, lattice.dx, lattice.dy, s ) ) { return false; }
    *offset = ( gi * ( p.x - x0 ) + gj * ( p.y - y0 ) ) / s;
    *r = p.z - *offset;
    return true;
}
template<class Source>
inline FitGradient FitGradientInfo( const Source& source, int32_t s, int64_t tau,
                                    int64_t x0, int64_t y0, int64_t gi, int64_t gj ) {
    FitGradient out{}; bool first = true;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t r, offset;
        if ( !FitResidual( p, s, x0, y0, gi, gj, &r, &offset ) ) { ++out.left; continue; }
        const int64_t a = p.fixed ? 0 : tau;
        const int64_t lo = FitMax( r - a, source.lowZ() - offset );
        const int64_t hi = FitMin( r + a, source.highZ() - offset );
        if ( first ) { out.lo = lo; out.hi = hi; out.rmin = r; out.rmax = r; out.el = r - a; out.eu = r + a; first = false; }
        else {
            out.lo = FitMax( out.lo, lo ); out.hi = FitMin( out.hi, hi );
            out.rmin = FitMin( out.rmin, r ); out.rmax = FitMax( out.rmax, r );
            out.el = FitMax( out.el, r - a ); out.eu = FitMin( out.eu, r + a );
        }
    }
    return out; // Both axis pairs exist, so at least one on-lattice point joined.
}
template<class Source>
inline FitScore FitEvaluate( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                             int64_t gi, int64_t gj, int64_t z0, uint32_t left, bool diagnosis ) {
    FitScore score{}; score.valid = true; score.left = left; score.gi = gi; score.gj = gj; score.z0 = z0;
    uint64_t feasibleSum = 0;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t r, offset;
        if ( !FitResidual( p, s, x0, y0, gi, gj, &r, &offset ) ) { continue; }
        const int64_t move = FitAbs( z0 - r ); score.mmax = FitMax( score.mmax, move );
        if ( diagnosis ) {
            const int64_t excess = FitMax( 0, move - ( p.fixed ? 0 : tau ) );
            score.emax = FitMax( score.emax, excess );
            score.esum = exact::detail::Add( score.esum, exact::detail::FromI64( excess ) );
            score.msum = exact::detail::Add( score.msum, exact::detail::FromI64( move ) );
        } else { feasibleSum += static_cast<uint64_t>( move ); }
    }
    if ( !diagnosis ) { score.msum = exact::detail::FromI64( static_cast<int64_t>( feasibleSum ) ); }
    return score;
}
inline bool FitMakeKey( int32_t s, int64_t x0, int64_t y0, const FitScore& score, Plane* key ) {
    const int64_t d = int64_t( s ) * score.z0 - score.gi * x0 - score.gj * y0;
    if ( exact::detail::CanonPlane( exact::detail::FromI64( -score.gi ), exact::detail::FromI64( -score.gj ),
             exact::detail::FromI64( s ), exact::detail::FromI64( d ), key, nullptr ) != OK ) { return false; }
    Triple triple{};
    if ( CanonicalTriple( *key, 1, &triple ) != OK ) { return false; }
#ifdef EXACT_TEST_FIT_ACCEPT_KEY
    if ( !EXACT_TEST_FIT_ACCEPT_KEY( *key ) ) { return false; }
#endif
    return true;
}
template<class Source>
inline int64_t FitExcessSlope( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                              int64_t gi, int64_t gj, int64_t z0 ) {
    int64_t slope = 0;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t r, offset;
        if ( !FitResidual( p, s, x0, y0, gi, gj, &r, &offset ) ) { continue; }
        const int64_t a = p.fixed ? 0 : tau;
        if ( z0 < r - a ) { --slope; } else if ( z0 >= r + a ) { ++slope; }
    }
    return slope;
}
template<class Source>
inline int64_t FitSlopeBoundary( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                                int64_t gi, int64_t gj, int64_t lo, int64_t hi, bool strict ) {
    while ( lo < hi ) {
        const int64_t mid = lo + ( hi - lo ) / 2;
        const int64_t slope = FitExcessSlope( source, s, tau, x0, y0, gi, gj, mid );
        if ( strict ? slope > 0 : slope >= 0 ) { hi = mid; } else { lo = mid + 1; }
    }
    return lo;
}
template<class Source>
inline FitScore FitDiagnosticGradient( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                                      int64_t gi, int64_t gj, const FitGradient& g ) {
    const int64_t excess = FitMax( 0, FitCeil( g.el - g.eu, 2 ) );
    const int64_t lo = g.el - excess, hi = g.eu + excess;
    const int64_t sl = FitSlopeBoundary( source, s, tau, x0, y0, gi, gj, lo, hi, false );
    const int64_t sh = FitSlopeBoundary( source, s, tau, x0, y0, gi, gj, lo, hi, true );
    const int64_t mid = FitFloor( g.rmin + g.rmax, 2 );
    const int64_t a = FitClamp( mid, sl, sh ), b = FitClamp( mid + 1, sl, sh );
    FitScore best = FitEvaluate( source, s, tau, x0, y0, gi, gj, a, g.left, true );
    if ( b != a ) {
        const FitScore other = FitEvaluate( source, s, tau, x0, y0, gi, gj, b, g.left, true );
        if ( FitScoreLess( other, best, true ) ) { best = other; }
    }
    return best;
}
template<class Source>
inline void FitFailureDiags( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                             const FitScore& ref, Diag* d, uint32_t maxD ) {
    if ( maxD == 0 ) { return; }
    if ( ref.emax == 0 ) { d[0] = source.diag( DIAG_OVERFLOW, UINT32_MAX, 0, 0 ); return; }
    bool haveLast = false; int64_t lastE = 0, lastM = 0; uint32_t lastK = 0;
    for ( uint32_t out = 0; out < maxD; ++out ) {
        bool found = false; int64_t bestE = 0, bestM = 0, allowance = 0; uint32_t bestK = 0;
        for ( uint32_t k = source.first; k < source.end; ++k ) {
            if ( !source.active( k ) ) { continue; }
            const FitNode p = source.get( k ); int64_t r, offset;
            if ( !FitResidual( p, s, x0, y0, ref.gi, ref.gj, &r, &offset ) ) { continue; }
            const int64_t m = FitAbs( ref.z0 - r ), a = p.fixed ? 0 : tau, e = FitMax( 0, m - a );
            if ( e == 0 ) { continue; }
            if ( haveLast && !( e < lastE || ( e == lastE && ( m < lastM || ( m == lastM && k > lastK ) ) ) ) ) { continue; }
            if ( !found || e > bestE || ( e == bestE && ( m > bestM || ( m == bestM && k < bestK ) ) ) ) {
                found = true; bestE = e; bestM = m; bestK = k; allowance = a;
            }
        }
        if ( !found ) { break; }
        d[out] = source.diag( DIAG_RANGE, bestK, bestM, allowance );
        haveLast = true; lastE = bestE; lastM = bestM; lastK = bestK;
    }
}

// F8 (wave 2): the gj range a gi leaves to the main search. For two on-lattice points p, q (always admitted, offsets exact)
// r_q - r_p = dz - gi di - gj dj, and
// - g.lo <= g.hi needs |r_p - r_q| <= a_p + a_q (a = 0 fixed, tau otherwise): a gradient that fails is one the main loop
//   skips as g.lo > g.hi;
// - a move of at most M at both needs |r_p - r_q| <= 2 M: with a best of left 0 and max move M (cap = 2 M), a gradient that
//   fails has every candidate's max move above M, so it never beats the best (left >= 0 is compared first, then max move)
//   and the main loop breaks out of it unchanged.
// Necessary conditions only, so any subset of the points serves: the first 16 on-lattice points (lattice (i, j, z, a)).
struct FitLatticePoint { int64_t i, j, z, a; };
inline bool FitPrune( const FitLatticePoint* pts, uint32_t n, int64_t gi, int64_t cap, int64_t* gjLo, int64_t* gjHi ) {
    for ( uint32_t p = 0; p < n; ++p ) {
        for ( uint32_t q = p + 1; q < n; ++q ) {
            int64_t di = pts[q].i - pts[p].i, dj = pts[q].j - pts[p].j, dz = pts[q].z - pts[p].z;
            const int64_t width = FitMin( pts[p].a + pts[q].a, cap );
            if ( dj < 0 ) { di = -di; dj = -dj; dz = -dz; }
            const int64_t c = dz - gi * di;
            if ( dj == 0 ) {
                if ( c > width || c < -width ) { return false; }
                continue;
            }
            *gjLo = FitMax( *gjLo, FitCeil( c - width, dj ) ); *gjHi = FitMin( *gjHi, FitFloor( c + width, dj ) );
            if ( *gjLo > *gjHi ) { return false; }
        }
    }
    return true;
}
// F8 (wave 2): the on-lattice points of a source by row (j, i, index) or by column (i, j, index), as indices in a caller's
// int32 scratch; a heap sort, so no allocation.
template<class Source>
inline bool FitLatticeLess( const Source& source, int32_t s, bool byRow, uint32_t a, uint32_t b ) {
    const FitLattice p = FitLocate( source.get( a ), s ), q = FitLocate( source.get( b ), s );
    const int64_t p0 = byRow ? p.j : p.i, q0 = byRow ? q.j : q.i, p1 = byRow ? p.i : p.j, q1 = byRow ? q.i : q.j;
    return p0 != q0 ? p0 < q0 : ( p1 != q1 ? p1 < q1 : a < b );
}
template<class Source>
inline void FitSortLattice( const Source& source, int32_t s, bool byRow, int32_t* a, uint32_t n ) {
    const auto less = [&]( int32_t x, int32_t y ) { return FitLatticeLess( source, s, byRow, uint32_t( x ), uint32_t( y ) ); };
    const auto sift = [&]( uint32_t node, uint32_t end ) {
        while ( node < end / 2 ) {
            uint32_t child = node * 2 + 1;
            if ( child + 1 < end && less( a[child], a[child + 1] ) ) { ++child; }
            if ( !less( a[node], a[child] ) ) { break; }
            const int32_t t = a[node]; a[node] = a[child]; a[child] = t; node = child;
        }
    };
    for ( uint32_t i = n / 2; i; --i ) { sift( i - 1, n ); }
    for ( uint32_t end = n; end > 1; --end ) { const int32_t t = a[0]; a[0] = a[end - 1]; a[end - 1] = t; sift( 0, end - 1 ); }
}
// scratch: null, or room for one int32 a source index (FitPoints passes its newZ and restores it). With it the axis pairs
// are taken row by row and column by column (the same unordered pairs as the all-pairs pass: same j and different i, same i
// and different j), so the pass costs the rows' and columns' pairs, not every pair of points.
template<class Source>
inline Status FitSearch( const Source& source, int32_t s, int32_t tolerance,
                         FitScore* result, int64_t* x0, int64_t* y0, Diag* d, uint32_t maxD, int32_t* scratch = nullptr ) {
    const int64_t tau = tolerance;
    // P7 status precedence: all Point-budget checks precede every lattice check.
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t value = 0, limit = 0;
        if ( FitAbs( p.x ) > 132096 ) { value = p.x; limit = 132096; }
        else if ( FitAbs( p.y ) > 132096 ) { value = p.y; limit = 132096; }
        else if ( FitAbs( p.z ) > 262143 ) { value = p.z; limit = 262143; }
        if ( limit ) { if ( maxD ) { d[0] = source.diag( DIAG_RANGE, k, value, limit ); } return OUT_OF_RANGE; }
    }
    bool first = true;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); const FitLattice a = FitLocate( p, s );
        const int64_t ax = FitAbs( a.dx ), ay = FitAbs( a.dy );
        const int64_t limit = p.displaced ? s / 2 - 1 : 0;
        if ( ax > limit || ay > limit ) {
            if ( maxD ) { d[0] = source.diag( DIAG_DISPLACE, k, ax > limit ? ax : ay, limit ); }
            return BADINPUT;
        }
        if ( first ) { *x0 = a.i * s; *y0 = a.j * s; first = false; }
        else { *x0 = FitMin( *x0, a.i * s ); *y0 = FitMin( *y0, a.j * s ); }
    }
    // F8 (wave 2): beside the box (2 tau a pair) the same pairs give the tight box (a_p + a_q a pair, inside the box), and the
    // first 16 on-lattice points are kept for FitPrune; the main search visits the tight box less what FitPrune removes, each
    // removed gradient one that changes nothing there, in the same order. The box still decides BADINPUT and the diagnosis.
    FitAxis axisI{}, axisJ{}, tightI{}, tightJ{};
    FitLatticePoint lattice[16]; uint32_t numLattice = 0, numOn = 0;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); const FitLattice a = FitLocate( p, s );
        if ( !FitOnLattice( a ) ) { continue; }
        const int64_t ap = p.fixed ? 0 : tau;
        if ( numLattice < 16 ) { lattice[numLattice++] = { a.i, a.j, p.z, ap }; }
        if ( scratch ) { scratch[numOn++] = int32_t( k ); continue; }
        for ( uint32_t l = k + 1; l < source.end; ++l ) {
            if ( !source.active( l ) ) { continue; }
            const FitNode q = source.get( l ); const FitLattice b = FitLocate( q, s );
            if ( !FitOnLattice( b ) ) { continue; }
            const int64_t width = ap + ( q.fixed ? 0 : tau );
            if ( a.j == b.j && a.i != b.i ) { FitBound( &axisI, q.z - p.z, b.i - a.i, tau ); FitBoundWidth( &tightI, q.z - p.z, b.i - a.i, width ); }
            if ( a.i == b.i && a.j != b.j ) { FitBound( &axisJ, q.z - p.z, b.j - a.j, tau ); FitBoundWidth( &tightJ, q.z - p.z, b.j - a.j, width ); }
        }
    }
    for ( uint32_t pass = 0; scratch && pass < 2; ++pass ) {
        const bool byRow = pass == 0; FitAxis& axis = byRow ? axisI : axisJ; FitAxis& tight = byRow ? tightI : tightJ;
        FitSortLattice( source, s, byRow, scratch, numOn );
        for ( uint32_t lineFirst = 0, lineEnd = 0; lineFirst < numOn; lineFirst = lineEnd ) {
            const FitLattice head = FitLocate( source.get( uint32_t( scratch[lineFirst] ) ), s );
            for ( lineEnd = lineFirst + 1; lineEnd < numOn; ++lineEnd ) {
                const FitLattice c = FitLocate( source.get( uint32_t( scratch[lineEnd] ) ), s );
                if ( byRow ? c.j != head.j : c.i != head.i ) { break; }
            }
            for ( uint32_t x = lineFirst; x < lineEnd; ++x ) {
                const FitNode p = source.get( uint32_t( scratch[x] ) ); const FitLattice a = FitLocate( p, s );
                const int64_t ap = p.fixed ? 0 : tau;
                for ( uint32_t y = x + 1; y < lineEnd; ++y ) {
                    const FitNode q = source.get( uint32_t( scratch[y] ) ); const FitLattice b = FitLocate( q, s );
                    const int64_t delta = byRow ? b.i - a.i : b.j - a.j;
                    if ( !delta ) { continue; }
                    FitBound( &axis, q.z - p.z, delta, tau ); FitBoundWidth( &tight, q.z - p.z, delta, ap + ( q.fixed ? 0 : tau ) );
                }
            }
        }
    }
    if ( !axisI.set || !axisJ.set ) {
        if ( maxD ) { d[0] = source.diag( DIAG_RANGE, UINT32_MAX, INT32_MAX, 1 << 20 ); }
        return BADINPUT;
    }
    const uint64_t wi = axisI.lo > axisI.hi ? 0 : static_cast<uint64_t>( axisI.hi - axisI.lo + 1 );
    const uint64_t wj = axisJ.lo > axisJ.hi ? 0 : static_cast<uint64_t>( axisJ.hi - axisJ.lo + 1 );
    if ( wi && wj && ( wi > ( UINT64_C(1) << 20 ) / wj ) ) {
        const int64_t count = wi > uint64_t( INT32_MAX ) / wj ? INT32_MAX : static_cast<int64_t>( wi * wj );
        if ( maxD ) { d[0] = source.diag( DIAG_RANGE, UINT32_MAX, count, 1 << 20 ); }
        return BADINPUT;
    }
    FitScore best{};
    if ( wi && wj ) {
        const int64_t iLo = FitMax( axisI.lo, tightI.lo ), iHi = FitMin( axisI.hi, tightI.hi );
        const int64_t jLo = FitMax( axisJ.lo, tightJ.lo ), jHi = FitMin( axisJ.hi, tightJ.hi );
        for ( int64_t gi = iLo; gi <= iHi; ++gi ) {
            int64_t gjLo = jLo, gjHi = jHi;
            const int64_t cap = best.valid && best.left == 0 ? 2 * best.mmax : INT64_MAX;
            if ( !FitPrune( lattice, numLattice, gi, cap, &gjLo, &gjHi ) ) { continue; }
            for ( int64_t gj = gjLo; gj <= gjHi; ++gj ) {
                const FitGradient g = FitGradientInfo( source, s, tau, *x0, *y0, gi, gj );
                if ( g.lo > g.hi || ( best.valid && g.left > best.left ) ) { continue; }
                const int64_t mid = FitFloor( g.rmin + g.rmax, 2 );
                int64_t left = FitClamp( mid, g.lo, g.hi ), right = left + 1;
                while ( left >= g.lo || right <= g.hi ) {
                    FitScore a{}, b{};
                    if ( left >= g.lo ) { a = FitEvaluate( source, s, tau, *x0, *y0, gi, gj, left, g.left, false ); }
                    if ( right <= g.hi ) { b = FitEvaluate( source, s, tau, *x0, *y0, gi, gj, right, g.left, false ); }
                    const bool takeLeft = a.valid && ( !b.valid || FitScoreLess( a, b, false ) );
                    FitScore candidate = takeLeft ? a : b;
                    if ( !FitScoreLess( candidate, best, false ) ) { break; }
                    if ( FitMakeKey( s, *x0, *y0, candidate, &candidate.key ) ) { best = candidate; break; }
                    if ( takeLeft ) { --left; } else { ++right; }
                }
            }
        }
    }
    if ( best.valid ) { *result = best; return OK; }
    // F8 (wave 2): the diagnosis below only feeds FitFailureDiags, which writes nothing when maxD is 0.
    if ( !maxD ) { return DEGENERATE; }
    if ( !wi ) { axisI.lo = axisI.hi = FitEmptyAxis( axisI ); }
    if ( !wj ) { axisJ.lo = axisJ.hi = FitEmptyAxis( axisJ ); }
    FitScore reference{};
    for ( int64_t gi = axisI.lo; gi <= axisI.hi; ++gi ) {
        for ( int64_t gj = axisJ.lo; gj <= axisJ.hi; ++gj ) {
            const FitGradient g = FitGradientInfo( source, s, tau, *x0, *y0, gi, gj );
            if ( reference.valid && g.left > reference.left ) { continue; }
            const FitScore candidate = FitDiagnosticGradient( source, s, tau, *x0, *y0, gi, gj, g );
            if ( FitScoreLess( candidate, reference, true ) ) { reference = candidate; }
        }
    }
    FitFailureDiags( source, s, tau, *x0, *y0, reference, d, maxD );
    return DEGENERATE;
}
} // namespace detail

inline Status FitPoints( const FitPoint* pts, uint32_t n, int32_t step, int32_t tolerance,
                         int32_t* newZ, uint8_t* joined, Plane* key, Diag* d, uint32_t maxD ) {
    detail::FitClearDiags( d, maxD );
    if ( key ) { *key = Plane{}; }
    if ( newZ && pts ) { for ( uint32_t k = 0; k < n; ++k ) { newZ[k] = pts[k].z; } }
    if ( joined ) { for ( uint32_t k = 0; k < n; ++k ) { joined[k] = 0; } }
    if ( !pts || !newZ || !joined || !key || ( maxD && !d ) || n == 0 ||
         ( step != 64 && step != 128 && step != 256 ) || tolerance < 0 ) { return BADINPUT; }
    for ( uint32_t k = 0; k < n; ++k ) { if ( pts[k].fixed > 1 || pts[k].displaced > 1 ) { return BADINPUT; } }
    const detail::FitPointSource source{ pts, 0, n };
    detail::FitScore best{}; int64_t x0 = 0, y0 = 0;
    const Status status = detail::FitSearch( source, step, tolerance, &best, &x0, &y0, d, maxD, newZ );
    for ( uint32_t k = 0; k < n; ++k ) { newZ[k] = pts[k].z; }   // F8: newZ was FitSearch's scratch
    if ( status != OK ) { return status; }
    *key = best.key;
    for ( uint32_t k = 0; k < n; ++k ) {
        int64_t r, offset;
        if ( detail::FitResidual( source.get( k ), step, x0, y0, best.gi, best.gj, &r, &offset ) ) {
            newZ[k] = static_cast<int32_t>( best.z0 + offset ); joined[k] = 1;
        }
    }
    return OK;
}

inline Status FitRegion( Tile* t, const uint32_t* caps, uint32_t numCaps, int32_t tolerance,
                         int16_t* newZ, Diag* d, uint32_t maxD ) {
    detail::FitClearDiags( d, maxD );
    if ( t && t->samples && newZ ) { for ( uint32_t k = 0; k < t->numSamples; ++k ) { newZ[k] = t->samples[k].z; } }
    if ( !t || !caps || !newZ || !t->samples || !t->spans || ( maxD && !d ) || numCaps == 0 || tolerance < 0 ||
         ( t->step != 64 && t->step != 128 && t->step != 256 ) ) { return BADINPUT; }
    for ( uint32_t k = 0; k < numCaps; ++k ) {
        const uint32_t span = caps[k] >> 1, start = ( caps[k] & 1 ) ? 0 : 3;
        if ( span >= t->numSpans ) { return BADINPUT; }
        for ( uint32_t v = 0; v < 3; ++v ) { if ( t->spans[span].sample[start + v] >= t->numSamples ) { return BADINPUT; } }
    }
    for ( uint32_t k = 0; k < t->numSamples; ++k ) { newZ[k] = 0; }
    uint32_t first = t->numSamples, end = 0;
    for ( uint32_t k = 0; k < numCaps; ++k ) {
        const Span& span = t->spans[caps[k] >> 1]; const uint32_t start = ( caps[k] & 1 ) ? 0 : 3;
        for ( uint32_t v = 0; v < 3; ++v ) {
            const uint32_t index = span.sample[start + v]; newZ[index] = 1;
            if ( index < first ) { first = index; } if ( index >= end ) { end = index + 1; }
        }
    }
    const detail::FitRegionSource source{ t, newZ, first, end };
    detail::FitScore best{}; int64_t x0 = 0, y0 = 0;
    const Status status = detail::FitSearch( source, t->step, tolerance, &best, &x0, &y0, d, maxD );
    // Replacing a marker cannot affect another index, so no second scratch pass.
    for ( uint32_t k = 0; k < t->numSamples; ++k ) {
        const bool member = newZ[k] != 0; newZ[k] = t->samples[k].z;
        if ( status == OK && member ) {
            int64_t r, offset;
            if ( detail::FitResidual( source.get( k ), t->step, x0, y0, best.gi, best.gj, &r, &offset ) ) {
                newZ[k] = static_cast<int16_t>( best.z0 + offset - t->origin[2] );
            }
        }
    }
    return status;
}

}} // namespace exact::terrain
#endif // EXACT_PART_T4_FIT_H

// ExactTerrain part T5 -- exact queries (M2.8).
//
// Derivation. For e1=p1-p0, e2=p2-p0 and n=e1 cross e2, D=n.z>0,
// z=z0-(n.x*(x-x0)+n.y*(y-y0))/D. At the centroid z=sum(z_i)/3.
// Multiplication of the clearance margin by 3D gives
// M3=D*(sum(g_i)-sum(f_i))-3*H*D-3*r*(|nf.x|+|nf.y|+|ng.x|+|ng.y|).
// Its sign is exact in I128 even for arbitrary int16 samples and int32 r,H.
// Triangle/box intersection uses all five separating axes; touching a boundary
// separates because the triangle is closed and the box is open. r=0 is empty.
//
// For cap blending put q=p-w*v0. The homogeneous barycentric numerators,
// after cancelling one w, are l1=det(q,e2), l2=det(e1,q), l0=wD-l1-l2.
// n.q=0 checks the plane; l_i/(wD) are the weights, including on edges.
// On a side let t=A/B, B=w*abs(e_axis)>0, with the dominant XY axis.
// U=abs(e_axis)*(pz-w*zb0)-A*(zb1-zb0),
// V=B*(zt0-zb0)+A*((zt1-zt0)-(zb1-zb0)), so s=U/V.
// Bb=B*b0+A*(b1-b0), Bt=B*t0+A*(t1-t0). The final value is
// [Bb*(V-U)+Bt*U]/(B*V), or Bb/B when V=0. No intermediate division
// or rounding occurs; floor((2*n+d)/(2*d)) implements half up.
// The opposite cap weight vanishes on an edge; s=0/1 gives the same line
// value on a side, and t=0/1 gives the shared vertical edge's affine value.
// Thus both faces give the same byte when they hold the same samples at the
// edge's endpoints. I128 handles cap numerators; I256 handles side products.
//
// Contact: a standing box rests on the triangle under its support corner,
// centroid+r*(sgn(df/dx),sgn(df/dy)), up to r*sqrt(2) away (24 units per
// sloped axis for aas48), usually in a neighbouring triangle. Headroom's
// uniformity scan covers the triangles met by the box. The clearance interval
// starts at f+r*(|df/dx|+|df/dy|), not f: sample compiled AAS at or above
// that height, and use the support corner when joining an AAS floor to a span.
// IsFloor depends on (key,orient) only, for fixed gravity and threshold.
// NOFIT is a fact (director's rule, 2026-10-31): m<0 and either both support
// corners lie in the closed triangle T (floor c+r*sgn(grad f) = c-r*sgn(nf.xy),
// ceiling c-r*sgn(grad g) = c+r*sgn(ng.xy), sgn(0)=0), or the uniformity scan
// passes. Proof: T's own prisms bound the box over box & T, so the floor under
// the box is >= f+r(|df/dx|+|df/dy|) at its corner in T and the ceiling <=
// g-r(|dg/dx|+|dg/dy|) at its corner in T; with a uniform box both are exact.
// m<0 otherwise (a support corner off T, box not uniform) is CREASE: at a
// convex crease the true clearance can exceed the own-plane inequality.
//
// Invalid Headroom input returns CREASE (no claim). Required: positive step
// dividing 1024, N*N columns, in-range column/tri/local span and every accessed
// span/sample, non-null accessed arrays, nonnegative r,H, CCW floor XY, and
// matching floor/ceiling XY. Noncanonical IsFloor key or orient not +/-1 is
// false. Non-null pointers must address their advertised storage; output bounds
// arrays have three entries. Null bounds outputs are ignored. Float results
// assume IEEE binary32 round-to-nearest, gradual underflow (no FTZ/DAZ),
// correctly rounded float sqrt, and FP contraction disabled (TC2).
#ifndef EXACT_PART_T5_QUERIES_H
#define EXACT_PART_T5_QUERIES_H

#include <cstdint>
#include <cstddef>
#include <cmath>

namespace exact { namespace terrain {
namespace queries_detail {
namespace arithmetic = exact::detail;

inline int32_t Saturate( int64_t v ) {
    return v < INT32_MIN ? INT32_MIN : ( v > INT32_MAX ? INT32_MAX : static_cast<int32_t>( v ) );
}
inline int64_t Abs( int64_t v ) { return v < 0 ? -v : v; } // Inputs have magnitude <2^34.
inline I128 Times( I128 v, int64_t factor ) {
    // All callers' operands are bounded below; their products fit I128.
    bool exceeds = false;
    return arithmetic::MulI64( v, factor, &exceeds );
}
inline I128 Offset( int64_t coordinate, int64_t w, int64_t vertex ) {
    return arithmetic::Sub( arithmetic::FromI64( coordinate ), exact::Mul( w, vertex ) );
}
inline Point Relative( const Sample& s ) { return { s.x, s.y, s.z }; }
inline Point MapPoint( const Tile& t, const Sample& s ) {
    return { int64_t(t.origin[0]) + s.x, int64_t(t.origin[1]) + s.y, int64_t(t.origin[2]) + s.z };
}
inline Point Cross( const Point p[3] ) {
    // Each difference is <=65535, so each cross component has magnitude <2^33.
    const int64_t ax = p[1].x-p[0].x, ay = p[1].y-p[0].y, az = p[1].z-p[0].z;
    const int64_t bx = p[2].x-p[0].x, by = p[2].y-p[0].y, bz = p[2].z-p[0].z;
    return { ay*bz-az*by, az*bx-ax*bz, ax*by-ay*bx };
}
inline bool ReadCap( const Tile& t, uint32_t index, bool top, Point out[3] ) {
    if ( t.spans == nullptr || index >= t.numSpans || t.samples == nullptr ) { return false; }
    const Span& s = t.spans[index];
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t sample = s.sample[k+(top ? 3 : 0)];
        if ( sample >= t.numSamples ) { return false; }
        out[k] = Relative( t.samples[sample] );
    }
    return true;
}
inline bool Key( const Point p[3], Plane* key ) {
    return exact::PlaneFromPoints( p[0], p[1], p[2], key, nullptr ) == OK;
}
inline bool SameKey( const Plane& a, const Plane& b ) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}
inline bool SpanRange( const Tile& t, const Column& c, uint32_t tri ) {
    return uint32_t(c.first[tri])+uint32_t(c.count[tri]) <= t.numSpans &&
        ( c.count[tri] == 0 || t.spans != nullptr );
}

inline int64_t VertexIndex( const Sample& s, uint32_t step, uint32_t n ) {
    // Valid I1 samples have nonnegative XY, and their rounded vertex is unique.
    // Signed intermediates also keep arbitrary int16 coordinates harmless.
    const int64_t i = ( 2*int64_t(s.x)+step )/( 2*int64_t(step) );
    const int64_t j = ( 2*int64_t(s.y)+step )/( 2*int64_t(step) );
    return j*(int64_t(n)+1)+i;
}
inline bool VertexXY( const Tile& t, uint32_t n, uint32_t i, uint32_t j, Point* p ) {
    *p = { int64_t(i)*t.step, int64_t(j)*t.step, 0 };
    if ( t.numSamples == 0 ) { return true; }
    if ( t.samples == nullptr ) { return false; }
    const int64_t wanted = int64_t(j)*(int64_t(n)+1)+i;
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) {
        const uint32_t mid = lo+(hi-lo)/2;
        if ( VertexIndex( t.samples[mid], t.step, n ) < wanted ) { lo = mid+1; }
        else { hi = mid; }
    }
    if ( lo < t.numSamples && VertexIndex( t.samples[lo], t.step, n ) == wanted ) {
        p->x = t.samples[lo].x; p->y = t.samples[lo].y;
    }
    return true;
}
inline bool Footprint( const Tile& t, uint32_t n, uint32_t column, uint32_t tri, Point p[3] ) {
    const Column& c = t.cols[column];
    if ( c.diagonal > 1 || !SpanRange( t, c, tri ) ) { return false; }
    if ( c.count[tri] != 0 ) { return ReadCap( t, c.first[tri], false, p ); }
    static constexpr uint8_t offsets[2][2][3][2] = {
        { { {0,0}, {1,0}, {1,1} }, { {0,0}, {1,1}, {0,1} } },
        { { {0,0}, {1,0}, {0,1} }, { {1,0}, {1,1}, {0,1} } }
    };
    const uint32_t i = column%n, j = column/n;
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( !VertexXY( t, n, i+offsets[c.diagonal][tri][k][0],
                j+offsets[c.diagonal][tri][k][1], &p[k] ) ) { return false; }
    }
    return true;
}
inline bool Separated( const Point p[3], int64_t cx, int64_t cy, int64_t radius,
                       int64_t ax, int64_t ay ) {
    // Scaled sample XY <2^17, axes <2^16, C <2^17, radius <3*2^31:
    // projection/radius products and their sums have magnitude <2^51.
    int64_t lo = 3*(ax*p[0].x+ay*p[0].y), hi = lo;
    for ( uint32_t k = 1; k < 3; ++k ) {
        const int64_t v = 3*(ax*p[k].x+ay*p[k].y);
        if ( v < lo ) { lo = v; }
        if ( v > hi ) { hi = v; }
    }
    const int64_t center = ax*cx+ay*cy, extent = radius*(Abs(ax)+Abs(ay));
    return hi <= center-extent || lo >= center+extent;
}
inline bool Meets( const Point p[3], int64_t cx, int64_t cy, int64_t radius ) {
    if ( radius == 0 || Separated(p,cx,cy,radius,1,0) || Separated(p,cx,cy,radius,0,1) ) { return false; }
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t next = (k+1)%3;
        const int64_t dx = p[next].x-p[k].x, dy = p[next].y-p[k].y;
        if ( dx != 0 || dy != 0 ) {
            if ( Separated(p,cx,cy,radius,-dy,dx) ) { return false; }
        }
    }
    return true;
}

inline int64_t Sgn( int64_t v ) { return v > 0 ? 1 : ( v < 0 ? -1 : 0 ); }
// The point (x3/3, y3/3) in the closed CCW triangle p (D > 0). |x3|,|y3| < 2^34,
// 3*p and edge components < 2^18: each cross product is below 2^53.
inline bool InClosed( const Point p[3], int64_t x3, int64_t y3 ) {
    for ( uint32_t k = 0; k < 3; ++k ) {
        const Point& a = p[k]; const Point& b = p[(k+1)%3];
        if ( (b.x-a.x)*(y3-3*a.y)-(b.y-a.y)*(x3-3*a.x) < 0 ) { return false; }
    }
    return true;
}

inline uint8_t RoundByte( I128 numerator, I128 denominator ) {
    const I128 q = arithmetic::DivFloor( arithmetic::Add( arithmetic::Add(numerator,numerator), denominator ),
        arithmetic::Add(denominator,denominator) );
    return static_cast<uint8_t>( q.lo ); // Convex interpolation gives 0..255.
}
inline uint8_t RoundByte( arithmetic::I256 numerator, arithmetic::I256 denominator ) {
    const arithmetic::I256 q = arithmetic::DivFloor(
        arithmetic::Add( arithmetic::Add(numerator,numerator), denominator ), arithmetic::Add(denominator,denominator) );
    return static_cast<uint8_t>( q.w[0] );
}
} // namespace queries_detail

inline void TileBounds( const Tile& t, const FoldParams&, int32_t mins[3], int32_t maxs[3] ) {
    int64_t zlo = 0, zhi = 0;
    if ( t.samples != nullptr && t.numSamples != 0 ) {
        zlo = zhi = t.samples[0].z;
        for ( uint32_t i = 1; i < t.numSamples; ++i ) {
            if ( t.samples[i].z < zlo ) { zlo = t.samples[i].z; }
            if ( t.samples[i].z > zhi ) { zhi = t.samples[i].z; }
        }
    }
    for ( uint32_t a = 0; a < 3; ++a ) {
        int64_t lo = int64_t(t.origin[a])+(a == 2 ? zlo : 0);
        int64_t hi = int64_t(t.origin[a])+(a == 2 ? zhi : 1024);
        if ( mins != nullptr ) { mins[a] = queries_detail::Saturate(lo); }
        if ( maxs != nullptr ) { maxs[a] = queries_detail::Saturate(hi); }
    }
}

inline bool IsFloorG( const Plane& key, int orient, float minFloorCos, const float gravity[3] ) {
    if ( gravity == nullptr ) { return false; }
    Triple triple;
    if ( exact::CanonicalTriple(key,orient,&triple) != OK ) { return false; }
    float plane[4]; exact::EngineFloatPlane(triple,plane);
    const float x = gravity[0], y = gravity[1], z = gravity[2];
    const float sqr = exact::detail::TripleFloatAdd( exact::detail::TripleFloatAdd(
        exact::detail::TripleFloatMul(x,x), exact::detail::TripleFloatMul(y,y) ), exact::detail::TripleFloatMul(z,z) );
    volatile float inv = sqr > 0x1p-126f ? std::sqrt( exact::detail::TripleFloatDiv(1.0f,sqr) ) : 1e30f;
    const float ix = -exact::detail::TripleFloatMul(x,inv);
    const float iy = -exact::detail::TripleFloatMul(y,inv);
    const float iz = -exact::detail::TripleFloatMul(z,inv);
    const float dot = exact::detail::TripleFloatAdd( exact::detail::TripleFloatAdd(
        exact::detail::TripleFloatMul(plane[0],ix), exact::detail::TripleFloatMul(plane[1],iy) ),
        exact::detail::TripleFloatMul(plane[2],iz) );
    return dot > minFloorCos;
}
inline bool IsFloor( const Plane& key, int orient, float minFloorCos ) {
    const float gravity[3] = { 0.0f, 0.0f, -1050.0f };
    return IsFloorG(key,orient,minFloorCos,gravity);
}

inline uint32_t Headroom( const Tile& t, uint32_t column, uint32_t tri, uint32_t span,
                          int32_t halfWidth, int32_t height ) {
    using namespace queries_detail;
    if ( t.step == 0 || 1024%t.step != 0 || halfWidth < 0 || height < 0 ) { return CREASE; }
    const uint32_t n = 1024/t.step;
    if ( t.numCols != n*n || t.cols == nullptr || column >= t.numCols || tri > 1 || t.spans == nullptr ) { return CREASE; }
    const Column& own = t.cols[column];
    if ( own.diagonal > 1 || !SpanRange(t,own,tri) || span >= own.count[tri] ) { return CREASE; }
    const uint32_t index = uint32_t(own.first[tri])+span;
    Point f[3], g[3]; Plane floorKey, ceilingKey;
    if ( !ReadCap(t,index,true,f) || !Key(f,&floorKey) ) { return CREASE; }
    const Point nf = Cross(f);
    if ( nf.z <= 0 ) { return CREASE; }
    const bool ceiling = span+1 < own.count[tri];
    const int64_t cx = f[0].x+f[1].x+f[2].x, cy = f[0].y+f[1].y+f[2].y;   // 3 * centroid
    const int64_t radius = 3*int64_t(halfWidth);
    bool negative = false;
    if ( ceiling ) {
        if ( !ReadCap(t,index+1,false,g) || !Key(g,&ceilingKey) ) { return CREASE; }
        for ( uint32_t k = 0; k < 3; ++k ) {
            if ( f[k].x != g[k].x || f[k].y != g[k].y ) { return CREASE; }
        }
        const Point ng = Cross(g);
        const int64_t delta = g[0].z+g[1].z+g[2].z-f[0].z-f[1].z-f[2].z;
        const int64_t slopes = Abs(nf.x)+Abs(nf.y)+Abs(ng.x)+Abs(ng.y);
        const I128 m3 = arithmetic::Sub( arithmetic::Sub( exact::Mul(nf.z,delta),
            exact::Mul(3*int64_t(height),nf.z) ), exact::Mul(3*int64_t(halfWidth),slopes) );
        negative = arithmetic::Sign(m3) < 0;
        // NOFIT is a fact when both support corners lie in closed T (see the header).
        if ( negative && InClosed(f,cx-radius*Sgn(nf.x),cy-radius*Sgn(nf.y)) &&
             InClosed(f,cx+radius*Sgn(ng.x),cy+radius*Sgn(ng.y)) ) { return NOFIT; }
    }
    // Otherwise the verdict needs a uniform box: every failure below is CREASE.
    const uint32_t uniform = negative ? NOFIT : FITS;
    if ( halfWidth == 0 ) { return uniform; }
    if ( cx-radius < 0 || cx+radius > 3072 || cy-radius < 0 || cy+radius > 3072 ) { return CREASE; }
    for ( uint32_t col = 0; col < t.numCols; ++col ) {
        for ( uint32_t tr = 0; tr < 2; ++tr ) {
            if ( col == column && tr == tri ) { continue; }
            Point footprint[3];
            if ( !Footprint(t,n,col,tr,footprint) ) { return CREASE; }
            if ( Cross(footprint).z <= 0 ) { return CREASE; }
            if ( !Meets(footprint,cx,cy,radius) ) { continue; }
            const Column& c = t.cols[col];
            bool match = false;
            for ( uint32_t j = 0; j < c.count[tr]; ++j ) {
                const uint32_t candidate = uint32_t(c.first[tr])+j;
                Point cap[3]; Plane key;
                if ( !ReadCap(t,candidate,true,cap) ) { return CREASE; }
                if ( !Key(cap,&key) || !SameKey(key,floorKey) ) { continue; }
                if ( !ceiling ) {
                    if ( j+1 == c.count[tr] ) { match = true; break; }
                } else if ( j+1 < c.count[tr] ) {
                    if ( !ReadCap(t,candidate+1,false,cap) ) { return CREASE; }
                    if ( Key(cap,&key) && SameKey(key,ceilingKey) ) { match = true; break; }
                }
            }
            if ( !match ) { return CREASE; }
        }
    }
    return uniform;
}

inline uint32_t SpanIndexById( const Tile& t, uint32_t spanId ) {
    if ( t.spans != nullptr ) {
        for ( uint32_t i = 0; i < t.numSpans; ++i ) { if ( t.spans[i].id == spanId ) { return i; } }
    }
    return UINT32_C(0xffffffff);
}

inline Status BlendAtIndex( const Tile& t, uint32_t spanIndex, uint8_t role, const RPoint& p, uint8_t* blend ) {
    using namespace queries_detail;
    if ( blend == nullptr || spanIndex >= t.numSpans || t.spans == nullptr || role > ROLE_SIDE2 ) { return BADINPUT; }
    const Span& span = t.spans[spanIndex];
    if ( t.samples == nullptr ) { return BADINPUT; }
    // Validate all six before the rational-point budget, in the frozen order.
    for ( uint32_t k = 0; k < 6; ++k ) { if ( span.sample[k] >= t.numSamples ) { return BADINPUT; } }
    if ( !exact::detail::RPointBudget(p) ) { return OUT_OF_RANGE; }
    if ( role == ROLE_TOP || role == ROLE_BOTTOM ) {
        Point v[3]; uint8_t b[3];
        for ( uint32_t k = 0; k < 3; ++k ) {
            const Sample& sample = t.samples[span.sample[k+(role == ROLE_TOP ? 3 : 0)]];
            v[k] = MapPoint(t,sample); b[k] = sample.blend;
        }
        const Point normal = Cross(v);
        if ( normal.z == 0 ) { return BADINPUT; }
        const I128 qx = Offset(p.x,p.w,v[0].x), qy = Offset(p.y,p.w,v[0].y), qz = Offset(p.z,p.w,v[0].z);
        // |q|<2^70, |n|<2^33: dot magnitude <2^105, safely I128.
        const I128 side = arithmetic::Add( arithmetic::Add(Times(qx,normal.x),Times(qy,normal.y)),Times(qz,normal.z) );
        if ( arithmetic::Sign(side) != 0 ) { return BADINPUT; }
        I128 denominator = exact::Mul(p.w,normal.z);
        I128 l[3];
        l[1] = arithmetic::Sub(Times(qx,v[2].y-v[0].y),Times(qy,v[2].x-v[0].x));
        l[2] = arithmetic::Sub(Times(qy,v[1].x-v[0].x),Times(qx,v[1].y-v[0].y));
        l[0] = arithmetic::Sub(arithmetic::Sub(denominator,l[1]),l[2]);
        if ( normal.z < 0 ) {
            denominator = arithmetic::Neg(denominator);
            for ( uint32_t k = 0; k < 3; ++k ) { l[k] = arithmetic::Neg(l[k]); }
        }
        for ( uint32_t k = 0; k < 3; ++k ) { if ( arithmetic::Sign(l[k]) < 0 ) { return BADINPUT; } }
        const I128 numerator = arithmetic::Add(arithmetic::Add(Times(l[0],b[0]),Times(l[1],b[1])),Times(l[2],b[2]));
        *blend = RoundByte(numerator,denominator);
        return OK;
    }
    const uint32_t k = role-ROLE_SIDE0, next = (k+1)%3;
    const Sample& b0 = t.samples[span.sample[k]], &b1 = t.samples[span.sample[next]];
    const Sample& t0 = t.samples[span.sample[k+3]], &t1 = t.samples[span.sample[next+3]];
    if ( b0.x != t0.x || b0.y != t0.y || b1.x != t1.x || b1.y != t1.y ) { return BADINPUT; }
    const Point v0 = MapPoint(t,b0);
    const int64_t ex = int64_t(b1.x)-b0.x, ey = int64_t(b1.y)-b0.y;
    if ( ex == 0 && ey == 0 ) { return BADINPUT; }
    const I128 qx = Offset(p.x,p.w,v0.x), qy = Offset(p.y,p.w,v0.y);
    if ( arithmetic::Sign(arithmetic::Sub(Times(qx,ey),Times(qy,ex))) != 0 ) { return BADINPUT; }
    const bool useX = Abs(ex) >= Abs(ey);
    const int64_t axis = useX ? ex : ey, extent = Abs(axis);
    I128 parameter = useX ? qx : qy;
    if ( axis < 0 ) { parameter = arithmetic::Neg(parameter); }
    const int64_t denominator = p.w*extent; // <2^53.
    if ( arithmetic::Sign(parameter) < 0 || exact::Cmp(parameter,arithmetic::FromI64(denominator)) > 0 ) { return BADINPUT; }
    const int64_t a = static_cast<int64_t>(parameter.lo); // 0<=a<=denominator<2^53.
    const int64_t dzb = int64_t(b1.z)-b0.z, dzt = int64_t(t1.z)-t0.z;
    const I128 u = arithmetic::Sub(Times(Offset(p.z,p.w,v0.z),extent),exact::Mul(a,dzb));
    const I128 v = arithmetic::Add(exact::Mul(denominator,int64_t(t0.z)-b0.z),exact::Mul(a,dzt-dzb));
    if ( arithmetic::Sign(u) < 0 || exact::Cmp(u,v) > 0 ) { return BADINPUT; }
    const I128 bb = arithmetic::Add(exact::Mul(denominator,b0.blend),exact::Mul(a,int64_t(b1.blend)-b0.blend));
    if ( arithmetic::Sign(v) == 0 ) {
        *blend = RoundByte(bb,arithmetic::FromI64(denominator));
    } else {
        const I128 bt = arithmetic::Add(exact::Mul(denominator,t0.blend),exact::Mul(a,int64_t(t1.blend)-t0.blend));
        // After membership tests 0<=u<=v<2^71, 0<=bb,bt<2^61. Products
        // may exceed I128 (up to 133 bits), so keep the final ratio in I256.
        const arithmetic::I256 numerator = arithmetic::Add(arithmetic::Mul(bb,arithmetic::Sub(v,u)),arithmetic::Mul(bt,u));
        *blend = RoundByte(numerator,arithmetic::Mul(arithmetic::FromI64(denominator),v));
    }
    return OK;
}
inline Status BlendAt( const Tile& t, uint32_t spanId, uint8_t role, const RPoint& p, uint8_t* blend ) {
    const uint32_t index = SpanIndexById(t,spanId);
    return index == UINT32_C(0xffffffff) ? BADINPUT : BlendAtIndex(t,index,role,p,blend);
}

}} // namespace exact::terrain
#endif // EXACT_PART_T5_QUERIES_H

// ExactTerrain part T7 -- atomic packed-array edits (M2.10).
// Derivation: affine cap differences attain their extrema at the three vertices;
// an unmixed sign therefore proves one ordering over the entire triangle. All
// geometry is decided before packing. A virtual reference is uint32_t, so even
// oldCount == 65535 leaves room for six provisional boundary samples. Two passes
// over the virtual output mark live samples, then pack/remap by sorted keys.
// Caller-owned tails hold the complete candidate; the only commit is an ascending
// copy after Validate. Scratch bytes beyond live counts are unspecified on failure.
// Assumptions: caller pointers address the declared arrays and readable strings;
// mutable array allocations are disjoint; name/material strings and their pointer
// table are immutable storage outside those allocations. At a new coincident
// carve boundary, the first cap in height order supplies its one shared blend.
// Null diagnostics are allowed. Aliased
// diagnostic outputs are rejected without writing them (atomicity wins).
// Rev R (WP2.0): validation is T2m's plain-map rule for one tile (E7Validate, an 8-word index); the contact refusals
// I12/I13 and their approximations, the cell parameters and the line-pinch-only rule are struck (R1, R4): a point
// pinch (one shared sample) is legal; no approximation is offered (round 2: EditApprox and the Ex forms' p and approx gone).
// R2's candidate-only validation optimization contradicts R1: carving away an
// invalid thin span heals the input. Mutators therefore validate input as well as
// candidate, sequentially. Canonicalize alone intentionally repairs input I1.
// No-op calls require a valid input but need no tail capacity or unused IDs.
#ifndef EXACT_PART_T7_EDIT_H
#define EXACT_PART_T7_EDIT_H

#include <cstdint>
#include <cstddef>

namespace exact { namespace terrain {

// IntervalOp is declared in T0 (SC2.10, Revision 3); the public forms are defined after the detail namespace.
namespace detail {

inline bool E7Overlap( const void* a, uint64_t na, const void* b, uint64_t nb ) {
    if ( !a || !b || !na || !nb ) { return false; }
    const uintptr_t x = reinterpret_cast<uintptr_t>( a ), y = reinterpret_cast<uintptr_t>( b );
    return x <= y ? uint64_t( y - x ) < na : uint64_t( x - y ) < nb;
}
inline bool E7Range( const void* p, uint64_t bytes, size_t alignment ) {
    const uintptr_t x = reinterpret_cast<uintptr_t>( p );
    return ( !bytes || p ) && x % alignment == 0 && bytes <= uint64_t( UINTPTR_MAX - x );
}
inline bool E7OutputSafe( const TileEdit* e, const void* out, size_t bytes ) {
    if ( !out ) { return true; }
    if ( !E7Range( out, bytes, alignof( uint32_t ) ) ) { return false; }
    if ( !e ) { return true; }
    if ( !E7Range( e, sizeof( *e ), alignof( TileEdit ) ) || E7Overlap( e, sizeof( *e ), out, bytes ) ) { return false; }
    if ( !e->t ) { return true; }
    if ( !E7Range( e->t, sizeof( Tile ), alignof( Tile ) ) ) { return false; }
    // Both views matter even when their pointers disagree: the diagnostic for
    // that malformed call must not overwrite either view's live records.
    return !E7Overlap( e->t, sizeof( Tile ), out, bytes ) &&
        !E7Overlap( e->t->cols, uint64_t( e->t->numCols ) * sizeof( Column ), out, bytes ) &&
        !E7Overlap( e->t->spans, uint64_t( e->t->numSpans ) * sizeof( Span ), out, bytes ) &&
        !E7Overlap( e->t->samples, uint64_t( e->t->numSamples ) * sizeof( Sample ), out, bytes ) &&
        !E7Overlap( e->cols, uint64_t( e->t->numCols ) * sizeof( Column ), out, bytes ) &&
        !E7Overlap( e->spans, uint64_t( e->maxSpans ) * sizeof( Span ), out, bytes ) &&
        !E7Overlap( e->samples, uint64_t( e->maxSamples ) * sizeof( Sample ), out, bytes );
}
inline Diag E7Diag( const TileEdit* e, uint32_t code, int64_t a = 0, int64_t b = 0,
                    const Span* span = nullptr ) {
    const bool safe = e && E7Range( e, sizeof( *e ), alignof( TileEdit ) ) && e->t &&
        E7Range( e->t, sizeof( Tile ), alignof( Tile ) );
    return Diag{ code, safe ? e->t->tileId : 0, span ? span->id : 0, 0,
        span ? span->generation : 0, TVSat( a ), TVSat( b ) };
}
inline Status E7Fail( Diag* out, Status status, const Diag& d ) {
    if ( out ) { *out = d; } return status;
}
// The plain map's Validate for one tile, without Validate's 128 KiB index table (n = 1 needs 8 words).
inline uint32_t E7Validate( const Tile* t, Diag* first ) {
    uint32_t table[8]; TileIndex ix{};
    if ( BuildTileIndex( t, 1, table, 8, &ix ) != OK ) { *first = Diag{ DIAG_CANONICAL, 0, 0, 0, 0, 0, 0 }; return 1; }
    return ValidateTile( t, 1, ix, 0, first, 1 );
}
// Byte-copy sort access, verbatim from the shelved C3 (VArray, VSift, VSort): scratch tails get defined C++17 object
// lifetimes when supplied as raw storage. Heap sort; every T7 key is a total order, so the result is unique.
template <class T> struct E7VArray {
    unsigned char* data;
    inline T Get( size_t i ) const {
        T v = {}; unsigned char* dst = reinterpret_cast<unsigned char*>( &v );
        for ( size_t k = 0; k < sizeof( T ); ++k ) { dst[k] = data[i * sizeof( T ) + k]; }
        return v;
    }
    inline void Set( size_t i, const T& v ) const {
        const unsigned char* src = reinterpret_cast<const unsigned char*>( &v );
        for ( size_t k = 0; k < sizeof( T ); ++k ) { data[i * sizeof( T ) + k] = src[k]; }
    }
};
template <class T, class Less> inline void E7VSift( E7VArray<T> a, size_t node, size_t n, const Less& less ) {
    while ( node < n / 2 ) {
        size_t child = node * 2 + 1;
        if ( child + 1 < n && less( a.Get( child ), a.Get( child + 1 ) ) ) { ++child; }
        const T value = a.Get( node ), next = a.Get( child );
        if ( !less( value, next ) ) { break; }
        a.Set( node, next ); a.Set( child, value ); node = child;
    }
}
template <class T, class Less> inline void E7VSort( E7VArray<T> a, size_t n, const Less& less ) {
    for ( size_t i = n / 2; i != 0; --i ) { E7VSift( a, i - 1, n, less ); }
    for ( size_t i = n; i > 1; --i ) {
        const T t = a.Get( 0 ); a.Set( 0, a.Get( i - 1 ) ); a.Set( i - 1, t ); E7VSift( a, 0, i - 1, less );
    }
}
inline bool E7OutputInput( Diag* d, const void* input, uint64_t bytes ) {
    return !E7Overlap( d, sizeof( Diag ), input, bytes );
}
// This inexpensive pass also proves every index subsequently read is in range.
inline Status E7Structure( TileEdit* e, Diag* d ) {
    if ( !e || !E7Range( e, sizeof( *e ), alignof( TileEdit ) ) || !e->t ||
         !E7Range( e->t, sizeof( Tile ), alignof( Tile ) ) ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
    }
    const Tile& t = *e->t;
    if ( t.step != 64 && t.step != 128 && t.step != 256 ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_STEP, t.step, 128 ) );
    }
    const uint32_t n = 1024 / t.step;
    if ( t.numCols != n * n || t.cols != e->cols || t.spans != e->spans || t.samples != e->samples ||
         !e->cols || ( !e->spans && ( t.numSpans || e->maxSpans ) ) ||
         ( !e->samples && ( t.numSamples || e->maxSamples ) ) ||
         t.numSpans > e->maxSpans || t.numSamples > e->maxSamples ||
         t.numSpans > 65535 || t.numSamples > 65535 || !e->nextSpanId || !e->nextSampleId ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
    }
    const void* ptrs[5] = { e, e->t, e->cols, e->spans, e->samples };
    const uint64_t sizes[5] = { sizeof( *e ), sizeof( t ), uint64_t( t.numCols ) * sizeof( Column ),
        uint64_t( e->maxSpans ) * sizeof( Span ), uint64_t( e->maxSamples ) * sizeof( Sample ) };
    const size_t alignment[5] = { alignof( TileEdit ), alignof( Tile ), alignof( Column ), alignof( Span ), alignof( Sample ) };
    for ( uint32_t i = 0; i < 5; ++i ) {
        if ( !E7Range( ptrs[i], sizes[i], alignment[i] ) ) {
            return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
        }
        for ( uint32_t j = 0; j < i; ++j ) { if ( E7Overlap( ptrs[i], sizes[i], ptrs[j], sizes[j] ) ) {
            return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
        } }
    }
    uint8_t used[8192] = {};
    for ( uint32_t c = 0; c < t.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        const uint32_t first = t.cols[c].first[tr], count = t.cols[c].count[tr];
        if ( first + count > t.numSpans ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, c, tr ) ); }
        for ( uint32_t i = first; i < first + count; ++i ) {
            if ( TVBit( used, i ) ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, c, tr ) ); }
            TVSet( used, i );
        }
    } }
    for ( uint32_t i = 0; i < t.numSpans; ++i ) { if ( !TVSpanSafe( t, t.spans[i] ) ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, 0, 0, &t.spans[i] ) );
    } }
    return OK;
}
inline Status E7Input( TileEdit* e, Diag* d ) {
    Diag first{};
    if ( E7Validate( e->t, &first ) ) { return E7Fail( d, BADINPUT, first ); }
    return OK;
}
inline Status E7Target( TileEdit* e, uint32_t column, uint32_t tri, uint32_t stroke, Diag* d ) {
    if ( column >= e->t->numCols ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, column, e->t->numCols ) ); }
    if ( tri >= 2 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, tri, 2 ) ); }
    if ( !stroke ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, 0, 1 ) ); }
    if ( e->cols[column].flags & COL_HOLE ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, column, tri ) ); }
    return OK;
}

struct E7Span { Span value; uint32_t ref[6]; };
inline E7Span E7From( const Span& s ) {
    E7Span r{}; r.value = s; for ( uint32_t k = 0; k < 6; ++k ) { r.ref[k] = s.sample[k]; } return r;
}
inline bool E7Same( const E7Span& a, const Span& b ) {
    if ( a.value.id != b.id || a.value.flags != b.flags || a.value.lotag != b.lotag || a.value.hitag != b.hitag ) { return false; }
    for ( uint32_t k = 0; k < 6; ++k ) { if ( a.ref[k] != b.sample[k] ) { return false; } }
    for ( uint32_t k = 0; k < 3; ++k ) { if ( a.value.material[k] != b.material[k] ) { return false; } }
    return true;
}
enum E7Kind : uint32_t { E7_INTERVAL, E7_PINCH, E7_DETACH, E7_CANONICAL };
struct E7Job {
    TileEdit* e; E7Kind kind; uint32_t column, tri, stroke;
    Column cols[256]; E7Span target[32]; uint32_t numTarget;
    Sample made[6]; uint32_t madeVertex[6], numMade, numSpanIds;
    uint32_t from[3], to[3], numReplace;
    bool removed[256], pin[289], changed;
};
inline void E7Init( E7Job* j, TileEdit* e, E7Kind kind, uint32_t stroke ) {
    j->e = e; j->kind = kind; j->column = j->tri = 0; j->stroke = stroke;
    j->numTarget = j->numMade = j->numSpanIds = j->numReplace = 0; j->changed = false;
    for ( uint32_t i = 0; i < e->t->numCols; ++i ) { j->cols[i] = e->cols[i]; j->removed[i] = false; }
    for ( uint32_t i = 0; i < 289; ++i ) { j->pin[i] = false; }
}
inline const Sample& E7Sample( const E7Job& j, uint32_t ref ) {
    return ref < j.e->t->numSamples ? j.e->samples[ref] : j.made[ref - j.e->t->numSamples];
}
inline bool E7HoleCorner( const Tile& t, uint32_t v ) {
    const uint32_t n = 1024 / t.step;
    for ( uint32_t c = 0; c < t.numCols; ++c ) { if ( t.cols[c].flags & COL_HOLE ) {
        const uint32_t sw = c / n * ( n + 1 ) + c % n;
        if ( v == sw || v == sw + 1 || v == sw + n + 1 || v == sw + n + 2 ) { return true; }
    } }
    return false;
}
// Existing endpoints take precedence over stroke-sheet reuse, including wedges.
inline uint32_t E7Boundary( E7Job* j, uint32_t k, int16_t z, uint8_t blend ) {
    const Tile& t = *j->e->t; uint32_t vertices[3]; TVTriangle( t, j->column, j->tri, vertices );
    const Column& c = t.cols[j->column];
    for ( uint32_t s = 0; s < c.count[j->tri]; ++s ) { const Span& span = t.spans[c.first[j->tri] + s];
        for ( uint32_t cap = 0; cap < 2; ++cap ) {
            const uint32_t ref = span.sample[k + cap * 3]; if ( t.samples[ref].z == z ) { return ref; }
        }
    }
    // SC2.6 m5 (Revision 3): one sample per (vertex, z) in a tile, so an occupied (vertex, z) is reused whoever wrote it;
    // the stroke's own sample first (SC2.10's rule) when a pre-m5 input still holds duplicates.
    // F8 (wave 2): the view's samples are sorted by (vertex, z) here (a validated input, I1, or E7Build's output), so the
    // samples at (vertex, z) are one run, found by a binary search and scanned in index order as the whole-array scan was.
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) {
        const uint32_t mid = lo + ( hi - lo ) / 2; const Sample& s = t.samples[mid]; const uint32_t v = TVVertex( t, s );
        if ( v < vertices[k] || ( v == vertices[k] && s.z < z ) ) { lo = mid + 1; } else { hi = mid; }
    }
    uint32_t occupied = UINT32_MAX;
    for ( uint32_t i = lo; i < t.numSamples; ++i ) {
        const Sample& s = t.samples[i];
        if ( s.z != z || TVVertex( t, s ) != vertices[k] ) { break; }
        if ( s.generation == j->stroke ) { return i; }
        if ( occupied == UINT32_MAX ) { occupied = i; }
    }
    if ( occupied != UINT32_MAX ) { return occupied; }
    for ( uint32_t i = 0; i < j->numMade; ++i ) {
        if ( j->madeVertex[i] == vertices[k] && j->made[i].z == z ) { return t.numSamples + i; }
    }
    const uint32_t n = 1024 / t.step, v = vertices[k], m = j->numMade++;
    Sample s{ 0, j->stroke, int16_t( v % ( n + 1 ) * t.step ), int16_t( v / ( n + 1 ) * t.step ), z, blend, 0 };
    const uint32_t first = TVFirstVertex( t, v );   // F8: the first sample at v, by the same sort (was a whole-array scan)
    if ( first != UINT32_MAX ) { s.x = t.samples[first].x; s.y = t.samples[first].y; }
    if ( E7HoleCorner( t, v ) ) { s.flags = SAMPLE_PINNED; }
    j->made[m] = s; j->madeVertex[m] = v; return t.numSamples + m;
}
inline Status E7NewSpanId( E7Job* j, uint32_t* id, Diag* d ) {
    if ( uint64_t( j->e->nextSpanId ) + j->numSpanIds + 1 > UINT32_MAX ) {
        return E7Fail( d, CAPACITY, E7Diag( j->e, DIAG_CAPS, uint64_t( j->numSpanIds ) + 1, UINT32_MAX - j->e->nextSpanId ) );
    }
    *id = j->e->nextSpanId + j->numSpanIds++; return OK;
}
inline uint32_t E7Signs( const int32_t a[3], uint32_t* opposing ) {
    uint32_t mask = 0; int first = 0; *opposing = 0;
    for ( uint32_t k = 0; k < 3; ++k ) {
        const int sign = ( a[k] > 0 ) - ( a[k] < 0 ); mask |= a[k] < 0 ? 1u : ( a[k] > 0 ? 4u : 2u );
        if ( sign && !first ) { first = sign; }
        else if ( sign && sign != first && ( mask & 5u ) == 5u ) { *opposing = k; return mask; }
    }
    return mask;
}
inline Status E7Order( E7Job* j, const Span& span, uint32_t si, const int32_t diff[3], Diag* d ) {
    uint32_t bad = 0; const uint32_t sign = E7Signs( diff, &bad );
    if ( ( sign & 5u ) != 5u ) { return OK; }
    uint32_t vertices[3]; TVTriangle( *j->e->t, j->column, j->tri, vertices );
    return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_ORDER, vertices[bad], si, &span ) );
}
inline Status E7Append( E7Job* j, E7Span span, const Span* old, Diag* d ) {
    if ( j->numTarget >= 16 ) { return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_CAPS, j->numTarget + 1, 16 ) ); }
    if ( !old || !E7Same( span, *old ) ) { span.value.generation = j->stroke; j->changed = true; }
    int64_t sum = 0; int32_t maximum = -65536;
    for ( uint32_t k = 0; k < 3; ++k ) {
        const int32_t h = int32_t( E7Sample( *j, span.ref[k + 3] ).z ) - E7Sample( *j, span.ref[k] ).z;
        sum += h; if ( h > maximum ) { maximum = h; }
    }
    uint32_t vertices[3]; TVTriangle( *j->e->t, j->column, j->tri, vertices );
    if ( maximum < 4 ) {
        return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_THIN, vertices[0], j->numTarget, &span.value ) );
    }
    const Sample& a = E7Sample( *j, span.ref[0] ), &b = E7Sample( *j, span.ref[1] ), &c = E7Sample( *j, span.ref[2] );
    const int64_t det = ( int64_t( b.x ) - a.x ) * ( int64_t( c.y ) - a.y ) -
        ( int64_t( b.y ) - a.y ) * ( int64_t( c.x ) - a.x );
    if ( det * sum < 6 ) { return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_THIN, det * sum, 6, &span.value ) ); }
    j->target[j->numTarget++] = span; return OK;
}
inline Status E7CarvePlan( E7Job* j, const int16_t lo[3], const int16_t hi[3], Diag* d ) {
    const Tile& t = *j->e->t; const Column& c = t.cols[j->column];
    // Establish representability for the entire stack before judging thin pieces.
    for ( uint32_t si = 0; si < c.count[j->tri]; ++si ) {
        const Span& old = t.spans[c.first[j->tri] + si]; int32_t hb[3], tl[3], lb[3], th[3];
        bool below = true, above = true;
        for ( uint32_t k = 0; k < 3; ++k ) {
            const int32_t b = t.samples[old.sample[k]].z, top = t.samples[old.sample[k + 3]].z;
            hb[k] = int32_t( hi[k] ) - b; tl[k] = top - lo[k]; lb[k] = int32_t( lo[k] ) - b; th[k] = top - hi[k];
            below = below && hb[k] <= 0; above = above && tl[k] <= 0;
        }
        if ( below || above ) { continue; }
        const int32_t* diff[4] = { hb, tl, lb, th };
        for ( uint32_t q = 0; q < 4; ++q ) { const Status s = E7Order( j, old, si, diff[q], d ); if ( s != OK ) { return s; } }
    }
    for ( uint32_t si = 0; si < c.count[j->tri]; ++si ) {
        const Span& old = t.spans[c.first[j->tri] + si]; int32_t hb[3], tl[3], lb[3], th[3];
        bool below = true, above = true, lower = true, upper = true, lowerNonzero = false, upperNonzero = false;
        for ( uint32_t k = 0; k < 3; ++k ) {
            const int32_t b = t.samples[old.sample[k]].z, top = t.samples[old.sample[k + 3]].z;
            hb[k] = int32_t( hi[k] ) - b; tl[k] = top - lo[k]; lb[k] = int32_t( lo[k] ) - b; th[k] = top - hi[k];
            below = below && hb[k] <= 0; above = above && tl[k] <= 0;
            lower = lower && lb[k] >= 0; upper = upper && th[k] >= 0;
            lowerNonzero = lowerNonzero || lb[k] > 0; upperNonzero = upperNonzero || th[k] > 0;
        }
        if ( below || above ) { const Status s = E7Append( j, E7From( old ), &old, d ); if ( s != OK ) { return s; } continue; }
        lower = lower && lowerNonzero; upper = upper && upperNonzero; j->changed = true;
        if ( lower ) {
            E7Span out = E7From( old ); out.value.flags &= 56u;
            for ( uint32_t k = 0; k < 3; ++k ) { out.ref[k + 3] = E7Boundary( j, k, lo[k], t.samples[old.sample[k + 3]].blend ); }
            const Status s = E7Append( j, out, &old, d ); if ( s != OK ) { return s; }
        }
        if ( upper ) {
            E7Span out = E7From( old ); out.value.flags &= 7u;
            for ( uint32_t k = 0; k < 3; ++k ) { out.ref[k] = E7Boundary( j, k, hi[k], t.samples[old.sample[k]].blend ); }
            if ( lower ) { const Status s = E7NewSpanId( j, &out.value.id, d ); if ( s != OK ) { return s; } }
            const Status s = E7Append( j, out, &old, d ); if ( s != OK ) { return s; }
        }
    }
    return OK;
}
inline Status E7AddPlan( E7Job* j, const int16_t lo[3], const int16_t hi[3], const uint16_t material[3], Diag* d ) {
    const Tile& t = *j->e->t; const Column& c = t.cols[j->column];
    const uint32_t count = c.count[j->tri]; uint32_t begin = count, end = count, gap = 0;
    for ( uint32_t si = 0; si < count; ++si ) {
        const Span& old = t.spans[c.first[j->tri] + si]; int32_t hb[3], tl[3];
        bool below = true, above = true, hbZero = true, tlZero = true, bothPositive = true;
        for ( uint32_t k = 0; k < 3; ++k ) {
            hb[k] = int32_t( hi[k] ) - t.samples[old.sample[k]].z;
            tl[k] = int32_t( t.samples[old.sample[k + 3]].z ) - lo[k];
            below = below && hb[k] <= 0; above = above && tl[k] <= 0;
            hbZero = hbZero && hb[k] == 0; tlZero = tlZero && tl[k] == 0;
            bothPositive = bothPositive && hb[k] >= 0 && tl[k] >= 0;
        }
        if ( below && !hbZero ) { continue; }
        if ( above && !tlZero ) { gap = si + 1; continue; }
        if ( hbZero || tlZero || bothPositive ) { if ( begin == count ) { begin = si; } end = si + 1; continue; }
        Status status = E7Order( j, old, si, hb, d ); if ( status != OK ) { return status; }
        status = E7Order( j, old, si, tl, d ); if ( status != OK ) { return status; }
        return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_ORDER, 0, si, &old ) );
    }
    E7Span added{};
    if ( begin != count ) {
        const Span& lower = t.spans[c.first[j->tri] + begin], &upper = t.spans[c.first[j->tri] + end - 1];
        int32_t bl[3], th[3]; bool newBottom = false, newTop = false;
        for ( uint32_t k = 0; k < 3; ++k ) {
            bl[k] = int32_t( t.samples[lower.sample[k]].z ) - lo[k];
            th[k] = int32_t( t.samples[upper.sample[k + 3]].z ) - hi[k];
            newBottom = newBottom || bl[k] > 0; newTop = newTop || th[k] < 0;
        }
        Status s = E7Order( j, lower, begin, bl, d ); if ( s != OK ) { return s; }
        s = E7Order( j, upper, end - 1, th, d ); if ( s != OK ) { return s; }
        added = E7From( lower ); added.value.material[0] = newTop ? material[0] : upper.material[0];
        added.value.material[1] = newBottom ? material[1] : lower.material[1];
        added.value.material[2] = newTop || newBottom ? material[2] : lower.material[2];
        added.value.flags = uint16_t( ( newBottom ? 0 : lower.flags & 56u ) | ( newTop ? 0 : upper.flags & 7u ) );
        for ( uint32_t k = 0; k < 3; ++k ) {
            added.ref[k] = newBottom ? E7Boundary( j, k, lo[k], 0 ) : lower.sample[k];
            added.ref[k + 3] = newTop ? E7Boundary( j, k, hi[k], 0 ) : upper.sample[k + 3];
        }
        if ( end > begin + 1 ) { added.value.generation = j->stroke; j->changed = true; }
        gap = begin;
    } else {
        const Status s = E7NewSpanId( j, &added.value.id, d ); if ( s != OK ) { return s; }
        for ( uint32_t k = 0; k < 3; ++k ) {
            added.ref[k] = E7Boundary( j, k, lo[k], 0 ); added.ref[k + 3] = E7Boundary( j, k, hi[k], 0 );
            added.value.material[k] = material[k];
        }
    }
    for ( uint32_t si = 0; si <= count; ++si ) {
        if ( si == gap ) {
            const Span* old = begin == count ? nullptr : &t.spans[c.first[j->tri] + begin];
            const Status s = E7Append( j, added, old, d ); if ( s != OK ) { return s; }
        }
        if ( si < count && ( begin == count || si < begin || si >= end ) ) {
            const Span& old = t.spans[c.first[j->tri] + si]; const Status s = E7Append( j, E7From( old ), &old, d );
            if ( s != OK ) { return s; }
        }
    }
    return OK;
}
inline uint32_t E7Replace( const E7Job& j, uint32_t ref ) {
    for ( uint32_t i = 0; i < j.numReplace; ++i ) { if ( ref == j.from[i] ) { return j.to[i]; } }
    return ref;
}
// Output is streamed twice. Pinch's merge carries one span, independent of tile size.
template<class Visit> inline void E7Walk( const E7Job& j, const Visit& visit ) {
    const Tile& t = *j.e->t;
    for ( uint32_t c = 0; c < t.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        if ( j.kind == E7_DETACH && j.removed[c] ) { continue; }
        if ( j.kind == E7_INTERVAL && c == j.column && tr == j.tri ) {
            for ( uint32_t s = 0; s < j.numTarget; ++s ) { visit( c, tr, j.target[s] ); }
            continue;
        }
        E7Span pending{}; bool have = false;
        for ( uint32_t s = 0; s < t.cols[c].count[tr]; ++s ) {
            const Span& old = t.spans[t.cols[c].first[tr] + s]; E7Span out = E7From( old );
            if ( j.kind == E7_PINCH ) {
                for ( uint32_t k = 0; k < 6; ++k ) { out.ref[k] = E7Replace( j, out.ref[k] ); }
                if ( !E7Same( out, old ) ) { out.value.generation = j.stroke; }
                bool merge = have;
                for ( uint32_t k = 0; k < 3; ++k ) { merge = merge && pending.ref[k + 3] == out.ref[k]; }
                if ( merge ) {
                    for ( uint32_t k = 0; k < 3; ++k ) { pending.ref[k + 3] = out.ref[k + 3]; }
                    pending.value.material[0] = out.value.material[0];
                    pending.value.flags = uint16_t( ( pending.value.flags & 56u ) | ( out.value.flags & 7u ) );
                    pending.value.generation = j.stroke; continue;
                }
            }
            if ( have ) { visit( c, tr, pending ); }
            pending = out; have = true;
        }
        if ( have ) { visit( c, tr, pending ); }
    } }
}
inline bool E7SampleLess( const Tile& t, const Sample& a, const Sample& b ) {
    const uint32_t va = TVVertex( t, a ), vb = TVVertex( t, b );
    return va != vb ? va < vb : ( a.z != b.z ? a.z < b.z : a.id < b.id );
}
inline uint32_t E7Find( const Tile& t, const Sample& key ) {
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) { const uint32_t mid = lo + ( hi - lo ) / 2;
        if ( E7SampleLess( t, t.samples[mid], key ) ) { lo = mid + 1; } else { hi = mid; }
    }
    return lo;
}
// F8 (wave 2): bit counts over E7Build's used-sample bitmap (byte i >> 3, bit i & 7, as TVBit), 64 bits a word.
inline uint32_t E7Pop64( uint64_t x ) {
    x = x - ( ( x >> 1 ) & UINT64_C( 0x5555555555555555 ) );
    x = ( x & UINT64_C( 0x3333333333333333 ) ) + ( ( x >> 2 ) & UINT64_C( 0x3333333333333333 ) );
    x = ( x + ( x >> 4 ) ) & UINT64_C( 0x0F0F0F0F0F0F0F0F );
    return uint32_t( ( x * UINT64_C( 0x0101010101010101 ) ) >> 56 );
}
inline uint64_t E7Word( const uint8_t* bits, uint32_t w ) {
    uint64_t v = 0;
    for ( uint32_t q = 0; q < 8; ++q ) { v |= uint64_t( bits[8 * w + q] ) << ( 8 * q ); }
    return v;
}
// Builds the canonical candidate of job j (source: j->e's view) into spans[0, capSpans) and samples[0, capSamples), updates
// j->cols, and returns its view in *candidate and the new-sample count in *newCount. baseSpans/baseSamples only offset the
// CAPACITY diagnostic (records needed and available, counted from the start of the caller's arrays). Validates nothing.
inline Status E7Build( E7Job* j, Span* spans, uint64_t capSpans, Sample* samples, uint64_t capSamples, uint64_t baseSpans,
                       uint64_t baseSamples, Tile* candidateOut, uint32_t* newCountOut, Diag* d ) {
    TileEdit* e = j->e; const Tile& old = *e->t;
    uint8_t used[8192] = {}; bool newUsed[6] = {}; uint32_t ns = 0, nv = 0;
    uint32_t counts[256][2] = {};
    E7Walk( *j, [&]( uint32_t c, uint32_t tr, const E7Span& s ) {
        ++ns; ++counts[c][tr];
        for ( uint32_t k = 0; k < 6; ++k ) {
            if ( s.ref[k] < old.numSamples ) { TVSet( used, s.ref[k] ); }
            else { newUsed[s.ref[k] - old.numSamples] = true; }
        }
    } );
    for ( uint32_t i = 0; i < old.numSamples; ++i ) { if ( TVBit( used, i ) ) { ++nv; } }
    uint32_t newCount = 0;
    for ( uint32_t i = 0; i < j->numMade; ++i ) { if ( newUsed[i] ) { ++nv; ++newCount; } }
    if ( ns > 65535 || ns > capSpans ) {
        return E7Fail( d, CAPACITY, E7Diag( e, DIAG_CAPS, baseSpans + ns, baseSpans + capSpans ) );
    }
    if ( nv > 65535 || nv > capSamples ) {
        return E7Fail( d, CAPACITY, E7Diag( e, DIAG_CAPS, baseSamples + nv, baseSamples + capSamples ) );
    }
    if ( uint64_t( e->nextSampleId ) + newCount > UINT32_MAX ) {
        return E7Fail( d, CAPACITY, E7Diag( e, DIAG_CAPS, newCount, UINT32_MAX - e->nextSampleId ) );
    }
    uint32_t order[6] = {};   // F8: the used made samples by rank, i.e. in (vertex, z) order
    for ( uint32_t i = 0; i < j->numMade; ++i ) { if ( newUsed[i] ) {
        uint32_t rank = 0;
        for ( uint32_t k = 0; k < j->numMade; ++k ) { if ( newUsed[k] &&
            ( j->madeVertex[k] < j->madeVertex[i] || ( j->madeVertex[k] == j->madeVertex[i] && j->made[k].z < j->made[i].z ) ) ) { ++rank; } }
        j->made[i].id = e->nextSampleId + rank; order[rank] = i;
    } }
    if ( j->kind != E7_CANONICAL ) {
        // F8 (wave 2): one linear pass instead of the sort and a binary search a reference. Here the view's samples are
        // sorted by (vertex, z, id) with distinct keys (a validated input, I1, or this function's output) and a made sample's
        // (vertex, z) is free in the view (E7Boundary), so merging the used samples in index order with the used made
        // samples in rank order is the order E7VSort gives, and a sample's place in the merge is what E7Find returns: for an
        // old sample its rank among the used ones plus the made samples before it, for a made sample its rank plus the used
        // samples before it. E7_CANONICAL (an unsorted input, ids cleared for the lookup) keeps the sort below.
        uint32_t below[6] = {}, madeAt[6] = {}, prefix[1025]; uint32_t at = 0, r = 0, usedSoFar = 0; prefix[0] = 0;
        for ( uint32_t i = 0; i < old.numSamples; ++i ) {
            if ( !TVBit( used, i ) ) { continue; }
            while ( r < newCount && E7SampleLess( old, j->made[order[r]], old.samples[i] ) ) {
                below[r] = usedSoFar; madeAt[order[r]] = at; samples[at++] = j->made[order[r]]; ++r;
            }
            Sample s = old.samples[i];
            if ( j->kind == E7_DETACH && j->pin[TVVertex( old, s )] && !( s.flags & SAMPLE_PINNED ) ) {
                s.flags |= SAMPLE_PINNED; s.generation = j->stroke;
            }
            samples[at++] = s; ++usedSoFar;
        }
        while ( r < newCount ) { below[r] = usedSoFar; madeAt[order[r]] = at; samples[at++] = j->made[order[r]]; ++r; }
        const uint32_t words = ( old.numSamples + 63 ) / 64; uint64_t bits[1024];
        for ( uint32_t w = 0; w < words; ++w ) { bits[w] = E7Word( used, w ); prefix[w + 1] = prefix[w] + E7Pop64( bits[w] ); }
        const auto place = [&]( uint32_t ref ) -> uint32_t {
            if ( ref >= old.numSamples ) { return madeAt[ref - old.numSamples]; }
            const uint32_t w = ref >> 6, bit = ref & 63;
            const uint32_t rank = prefix[w] + ( bit ? E7Pop64( bits[w] & ( ( UINT64_C( 1 ) << bit ) - 1 ) ) : 0 );
            uint32_t before = 0; while ( before < newCount && below[before] <= rank ) { ++before; }
            return rank + before;
        };
        Tile candidate = old; candidate.cols = j->cols; candidate.spans = spans; candidate.samples = samples;
        candidate.numSpans = ns; candidate.numSamples = nv;
        at = 0;
        for ( uint32_t c = 0; c < old.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
            j->cols[c].first[tr] = uint16_t( at ); j->cols[c].count[tr] = uint8_t( counts[c][tr] ); at += counts[c][tr];
            if ( counts[c][tr] != old.cols[c].count[tr] ) { j->cols[c].generation = j->stroke; }
        } }
        at = 0;
        E7Walk( *j, [&]( uint32_t, uint32_t, const E7Span& in ) {
            Span s = in.value;
            for ( uint32_t k = 0; k < 6; ++k ) { s.sample[k] = uint16_t( place( in.ref[k] ) ); }
            spans[at++] = s;
        } );
        *candidateOut = candidate; *newCountOut = newCount; return OK;
    }
    uint32_t cursor = 0;
    for ( uint32_t i = 0; i < old.numSamples; ++i ) { if ( TVBit( used, i ) ) {
        Sample s = old.samples[i];
        if ( j->kind == E7_DETACH && j->pin[TVVertex( old, s )] && !( s.flags & SAMPLE_PINNED ) ) {
            s.flags |= SAMPLE_PINNED; s.generation = j->stroke;
        }
        samples[cursor++] = s;
    } }
    for ( uint32_t i = 0; i < j->numMade; ++i ) { if ( newUsed[i] ) { samples[cursor++] = j->made[i]; } }
    E7VSort( E7VArray<Sample>{ reinterpret_cast<unsigned char*>( samples ) }, nv,
        [&]( const Sample& a, const Sample& b ) { return E7SampleLess( old, a, b ); } );
    if ( j->kind == E7_CANONICAL ) {
        // SC2.6 m5 (Revision 3): Canonicalize merges samples at one (vertex, z); the lower id (first in sorted order)
        // survives and references to the others are remapped to it below (lookup by (vertex, z) with id 0).
        uint32_t kept = 0;
        for ( uint32_t i = 0; i < nv; ++i ) {
            if ( kept && samples[kept - 1].z == samples[i].z && TVVertex( old, samples[kept - 1] ) == TVVertex( old, samples[i] ) ) { continue; }
            samples[kept++] = samples[i];
        }
        nv = kept;
    }
    Tile candidate = old; candidate.cols = j->cols; candidate.spans = spans; candidate.samples = samples;
    candidate.numSpans = ns; candidate.numSamples = nv;
    cursor = 0;
    for ( uint32_t c = 0; c < old.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        j->cols[c].first[tr] = uint16_t( cursor ); j->cols[c].count[tr] = uint8_t( counts[c][tr] ); cursor += counts[c][tr];
        if ( j->kind != E7_CANONICAL && counts[c][tr] != old.cols[c].count[tr] ) { j->cols[c].generation = j->stroke; }
    } }
    cursor = 0;
    E7Walk( *j, [&]( uint32_t, uint32_t, const E7Span& in ) {
        Span s = in.value;
        for ( uint32_t k = 0; k < 6; ++k ) {
            Sample key = E7Sample( *j, in.ref[k] ); if ( j->kind == E7_CANONICAL ) { key.id = 0; }
            s.sample[k] = uint16_t( E7Find( candidate, key ) );
        }
        spans[cursor++] = s;
    } );
    if ( j->kind == E7_CANONICAL ) {
        for ( uint32_t c = 0; c < candidate.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
            Span* range = spans ? spans + j->cols[c].first[tr] : nullptr;
            E7VSort( E7VArray<Span>{ reinterpret_cast<unsigned char*>( range ) }, j->cols[c].count[tr],
                [&]( const Span& a, const Span& b ) {
                    for ( uint32_t k = 0; k < 6; ++k ) { const int16_t za = samples[a.sample[k]].z, zb = samples[b.sample[k]].z;
                        if ( za != zb ) { return za < zb; }
                    }
                    return a.id < b.id;
                } );
        } }
    }
    *candidateOut = candidate; *newCountOut = newCount; return OK;
}
// Copies a validated candidate down into the live records (ascending copy: the candidate lies above them).
inline void E7Commit( TileEdit* e, const Tile& candidate, const Column* cols, uint32_t spanIds, uint32_t sampleIds ) {
    for ( uint32_t i = 0; i < candidate.numSpans; ++i ) { e->spans[i] = candidate.spans[i]; }
    for ( uint32_t i = 0; i < candidate.numSamples; ++i ) { e->samples[i] = candidate.samples[i]; }
    for ( uint32_t i = 0; i < e->t->numCols; ++i ) { e->cols[i] = cols[i]; }
    e->t->numSpans = candidate.numSpans; e->t->numSamples = candidate.numSamples;
    e->nextSpanId += spanIds; e->nextSampleId += sampleIds;
}
inline Status E7Pack( E7Job* j, bool commit, Diag* d ) {
    TileEdit* e = j->e; const Tile& old = *e->t; Tile candidate{}; uint32_t newCount = 0;
    const Status status = E7Build( j, e->spans ? e->spans + old.numSpans : nullptr, uint64_t( e->maxSpans ) - old.numSpans,
        e->samples ? e->samples + old.numSamples : nullptr, uint64_t( e->maxSamples ) - old.numSamples, old.numSpans, old.numSamples,
        &candidate, &newCount, d );
    if ( status != OK ) { return status; }
    Diag first{};
    if ( E7Validate( &candidate, &first ) ) { return E7Fail( d, NONCONFORMING, first ); }
    if ( commit ) { E7Commit( e, candidate, j->cols, j->numSpanIds, newCount ); }
    return OK;
}

// *changed (optional) tells whether the edit changes anything (the drafted approximations' dry runs used it; since rev R
// no caller passes it).
inline Status E7IntervalRun( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             const uint16_t* material, uint32_t stroke, bool commit, Diag* d,
                             bool* changed = nullptr ) {
    if ( changed ) { *changed = false; }
    E7Job job{}; E7Init( &job, e, E7_INTERVAL, stroke ); job.column = column; job.tri = tri;
    if ( !material && lo[0] == hi[0] && lo[1] == hi[1] && lo[2] == hi[2] ) { return OK; }
    const Status s = material ? E7AddPlan( &job, lo, hi, material, d ) : E7CarvePlan( &job, lo, hi, d );
    if ( s != OK ) { return s; }
    if ( !job.changed && job.numTarget == e->cols[column].count[tri] ) { return OK; }
    if ( changed ) { *changed = true; }
    return E7Pack( &job, commit, d );
}
inline Status E7IntervalEntry( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                               const uint16_t* material, bool add, uint32_t stroke, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ||
         !E7OutputInput( d, lo, 3 * sizeof( int16_t ) ) ||
         !E7OutputInput( d, hi, 3 * sizeof( int16_t ) ) ||
         !E7OutputInput( d, material, add ? 3 * sizeof( uint16_t ) : 0 ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    status = E7Target( e, column, tri, stroke, d ); if ( status != OK ) { return status; }
    if ( !lo || !hi || ( add && !material ) ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) ); }
    int16_t a[3], b[3]; uint16_t mats[3] = {}; uint32_t vertices[3]; TVTriangle( *e->t, column, tri, vertices );
    for ( uint32_t k = 0; k < 3; ++k ) {
        a[k] = lo[k]; b[k] = hi[k];
        if ( a[k] > b[k] ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_ORDER, vertices[k], -1 ) ); }
        if ( add ) {
            mats[k] = material[k];
            if ( mats[k] >= e->t->numMaterials ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_MATERIAL, mats[k], e->t->numMaterials ) ); }
        }
    }
    Diag first{}; status = E7IntervalRun( e, column, tri, a, b, add ? mats : nullptr, stroke, true, &first );
    if ( status != OK ) { return E7Fail( d, status, first ); }
    return OK;
}
inline Status E7CarveIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                               uint32_t stroke, Diag* d ) {
    return E7IntervalEntry( e, column, tri, lo, hi, nullptr, false, stroke, d );
}
inline Status E7AddIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             const uint16_t material[3], uint32_t stroke, Diag* d ) {
    return E7IntervalEntry( e, column, tri, lo, hi, material, true, stroke, d );
}
inline Status E7PinchRun( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t mask,
                          uint32_t stroke, bool commit, Diag* d, bool* changed = nullptr ) {
    if ( changed ) { *changed = false; }
    E7Job j{}; E7Init( &j, e, E7_PINCH, stroke ); j.column = column; j.tri = tri;
    const Span& a = e->spans[e->cols[column].first[tri] + span], &b = e->spans[e->cols[column].first[tri] + span + 1];
    // R4: a point pinch (one shared vertex) is legal; the drafted line-pinch-only refusal is struck.
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( ( mask & ( 1u << k ) ) && a.sample[k + 3] != b.sample[k] ) {
            j.from[j.numReplace] = b.sample[k]; j.to[j.numReplace++] = a.sample[k + 3];
        }
    }
    if ( !j.numReplace ) { return OK; }
    if ( changed ) { *changed = true; }
    return E7Pack( &j, commit, d );
}
inline Status E7PinchVerticesEx( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask,
                               uint32_t stroke, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    status = E7Target( e, column, tri, stroke, d ); if ( status != OK ) { return status; }
    if ( !vertexMask || vertexMask > 7 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, vertexMask, 7 ) ); }
    const uint32_t count = e->cols[column].count[tri];
    if ( count < 2 || span >= count - 1 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, span, count ? count - 1 : 0 ) ); }
    Diag first{}; status = E7PinchRun( e, column, tri, span, vertexMask, stroke, true, &first );
    if ( status != OK ) { return E7Fail( d, status, first ); }
    return OK;
}
inline Status E7DetachColumnsEx( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t stroke,
                               Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ||
         !E7OutputInput( d, columns, uint64_t( n ) * sizeof( uint32_t ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    if ( !stroke ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, 0, 1 ) ); }
    if ( !columns && n ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) ); }
    E7Job j{}; E7Init( &j, e, E7_DETACH, stroke ); const uint32_t side = 1024 / e->t->step;
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t c = columns[i];
        if ( c >= e->t->numCols ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, c, e->t->numCols ) ); }
        if ( e->cols[c].flags & COL_HOLE ) { continue; }
        j.removed[c] = true; j.changed = true; j.cols[c].flags = COL_HOLE | COL_DETACHED; j.cols[c].generation = stroke;
        const uint32_t sw = c / side * ( side + 1 ) + c % side;
        j.pin[sw] = j.pin[sw + 1] = j.pin[sw + side + 1] = j.pin[sw + side + 2] = true;
    }
    return j.changed ? E7Pack( &j, true, d ) : OK;
}
inline Status E7CanonicalizeEx( TileEdit* e, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    Diag ignored{};
    if ( E7Validate( e->t, &ignored ) == 0 ) {
        // A valid tile is canonical except, before T2 refuses them (SC2.6 m5), duplicate (vertex, z) samples to merge.
        bool duplicate = false;
        for ( uint32_t i = 1; i < e->t->numSamples && !duplicate; ++i ) {
            const Sample& a = e->samples[i - 1], &b = e->samples[i];
            duplicate = a.z == b.z && TVVertex( *e->t, a ) == TVVertex( *e->t, b );
        }
        if ( !duplicate ) { return OK; }
    }
    E7Job j{}; E7Init( &j, e, E7_CANONICAL, 0 ); return E7Pack( &j, true, d );
}

// ---- CR3-4 batch (2C-3 REVIEW M1). The ops apply in their order to a working copy kept in the arrays' spare tail, whose
// halves are used alternately (each op that changes something reads one half, or the live records, and writes the other);
// no intermediate state is validated; the final state is validated once and copied down. The result is exactly that of
// calling CarveIntervalEx / AddIntervalEx for each op in turn with validation deferred to the end: each op's new samples
// are live in the working copy, so the (vertex, z, strokeId) sharing rule carries across ops, and new ids follow the
// per-op (vertex, z) rank. CAPACITY when an intermediate state does not fit in half the spare tail (callers size the
// spare tail at >= 2x the largest intermediate state and retry larger on CAPACITY; the result never depends on capacity
// beyond success). Column generations are restamped against the input (R9).
struct E7Work { Tile view; TileEdit e; Column cols[256]; };
inline void E7WorkInit( E7Work* w, const TileEdit* e ) {
    w->view = *e->t; for ( uint32_t i = 0; i < e->t->numCols; ++i ) { w->cols[i] = e->cols[i]; }
    w->view.cols = w->cols; w->e = *e; w->e.t = &w->view; w->e.cols = w->cols;
}
inline Status E7BatchStep( E7Work* w, const IntervalOp& op, const int16_t lo[3], const int16_t hi[3], uint32_t stroke,
                           Span* spans, uint64_t capSpans, Sample* samples, uint64_t capSamples, uint64_t baseSpans,
                           uint64_t baseSamples, bool* changed, Diag* d ) {
    *changed = false;
    if ( !op.add && lo[0] == hi[0] && lo[1] == hi[1] && lo[2] == hi[2] ) { return OK; }
    E7Job job{}; E7Init( &job, &w->e, E7_INTERVAL, stroke ); job.column = op.column; job.tri = op.tri;
    Status status = op.add ? E7AddPlan( &job, lo, hi, op.material, d ) : E7CarvePlan( &job, lo, hi, d );
    if ( status != OK ) { return status; }
    if ( !job.changed && job.numTarget == w->cols[op.column].count[op.tri] ) { return OK; }
    Tile candidate{}; uint32_t newCount = 0;
    status = E7Build( &job, spans, capSpans, samples, capSamples, baseSpans, baseSamples, &candidate, &newCount, d );
    if ( status != OK ) { return status; }
    for ( uint32_t i = 0; i < w->view.numCols; ++i ) { w->cols[i] = job.cols[i]; }
    w->view.spans = spans; w->view.samples = samples; w->view.numSpans = candidate.numSpans; w->view.numSamples = candidate.numSamples;
    w->e.spans = spans; w->e.samples = samples; w->e.nextSpanId += job.numSpanIds; w->e.nextSampleId += newCount;
    *changed = true; return OK;
}
// overrideOp < n replaces that op's bounds by (olo, ohi) (the drafted approximations' dry runs; since rev R every caller
// passes UINT32_MAX). The caller validated the input.
inline Status E7BatchRun( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t stroke,
                          uint32_t overrideOp, const int16_t* olo, const int16_t* ohi, bool commit, E7Work* w, Diag* d,
                          bool* changedOut = nullptr ) {
    if ( changedOut ) { *changedOut = false; }
    E7WorkInit( w, e );
    const uint64_t liveSpans = e->t->numSpans, liveSamples = e->t->numSamples;
    const uint64_t spareSpans = uint64_t( e->maxSpans ) - liveSpans, spareSamples = uint64_t( e->maxSamples ) - liveSamples;
    const uint64_t halfSpans = spareSpans / 2, halfSamples = spareSamples / 2;
    Span* regionSpans[2] = { e->spans ? e->spans + liveSpans : nullptr, e->spans ? e->spans + liveSpans + halfSpans : nullptr };
    Sample* regionSamples[2] = { e->samples ? e->samples + liveSamples : nullptr, e->samples ? e->samples + liveSamples + halfSamples : nullptr };
    const uint64_t capSpans[2] = { halfSpans, spareSpans - halfSpans }, capSamples[2] = { halfSamples, spareSamples - halfSamples };
    uint32_t next = 0; bool any = false;
    for ( uint32_t i = 0; i < n; ++i ) {
        const int16_t* lo = i == overrideOp ? olo : ops[i].lo; const int16_t* hi = i == overrideOp ? ohi : ops[i].hi;
        bool changed = false;
        const Status status = E7BatchStep( w, ops[i], lo, hi, stroke, regionSpans[next], capSpans[next], regionSamples[next],
            capSamples[next], liveSpans + ( next ? halfSpans : 0 ), liveSamples + ( next ? halfSamples : 0 ), &changed, d );
        if ( status != OK ) { return status; }
        if ( changed ) { any = true; next ^= 1u; }
    }
    if ( !any ) { return OK; }
    if ( changedOut ) { *changedOut = true; }
    for ( uint32_t c = 0; c < e->t->numCols; ++c ) {
        const Column& a = e->cols[c]; Column& b = w->cols[c];
        const bool differs = a.count[0] != b.count[0] || a.count[1] != b.count[1] || a.flags != b.flags;
        b.generation = differs ? stroke : a.generation;
    }
    // R9 for spans too: a span stamped by some op whose final content equals its input record (same id, sample ids,
    // materials, flags, tags) gets its input generation back (e.g. a carve and an add of the same void in one stroke).
    // F8 (wave 2): the input span with a stamped span's id is looked for in the same (column, tri) list first. Span ids are
    // unique in the validated input, so a hit there is the hit of the whole-array search; an id above every input id has
    // none; otherwise the whole array is searched as before.
    Span* finalSpans = const_cast<Span*>( w->view.spans );
    uint32_t maxId = 0;
    for ( uint32_t k = 0; k < e->t->numSpans; ++k ) { if ( e->spans[k].id > maxId ) { maxId = e->spans[k].id; } }
    for ( uint32_t c = 0; c < e->t->numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        const uint32_t inFirst = e->cols[c].first[tr], inEnd = inFirst + e->cols[c].count[tr];
        const uint32_t outFirst = w->cols[c].first[tr], outEnd = outFirst + w->cols[c].count[tr];
        for ( uint32_t i = outFirst; i < outEnd; ++i ) {
            Span& s = finalSpans[i]; if ( s.generation != stroke || s.id > maxId ) { continue; }
            const Span* found = nullptr;
            for ( uint32_t k = inFirst; k < inEnd && !found; ++k ) { if ( e->spans[k].id == s.id ) { found = &e->spans[k]; } }
            for ( uint32_t k = 0; k < e->t->numSpans && !found; ++k ) { if ( e->spans[k].id == s.id ) { found = &e->spans[k]; } }
            if ( !found ) { continue; }
            const Span& a = *found;
            bool same = a.flags == s.flags && a.lotag == s.lotag && a.hitag == s.hitag;
            for ( uint32_t q = 0; q < 3 && same; ++q ) { same = a.material[q] == s.material[q]; }
            for ( uint32_t q = 0; q < 6 && same; ++q ) { same = e->samples[a.sample[q]].id == w->view.samples[s.sample[q]].id; }
            if ( same ) { s.generation = a.generation; }
        }
    } }
    Diag first{};
    if ( E7Validate( &w->view, &first ) ) { return E7Fail( d, NONCONFORMING, first ); }
    if ( commit ) { E7Commit( e, w->view, w->cols, w->e.nextSpanId - e->nextSpanId, w->e.nextSampleId - e->nextSampleId ); }
    return OK;
}
inline Status E7ApplyIntervalsEx( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t stroke, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ||
         !E7OutputInput( d, ops, uint64_t( n ) * sizeof( IntervalOp ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    if ( !stroke ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, 0, 1 ) ); }
    if ( !ops && n ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) ); }
    for ( uint32_t i = 0; i < n; ++i ) {
        const IntervalOp& op = ops[i];
        if ( op.column >= e->t->numCols ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.column, e->t->numCols ) ); }
        if ( op.tri >= 2 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.tri, 2 ) ); }
        if ( op.add > 1 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.add, 1 ) ); }
        if ( e->cols[op.column].flags & COL_HOLE ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, op.column, op.tri ) ); }
        if ( i ) {
            const IntervalOp& q = ops[i - 1];
            const bool ascending = q.column != op.column ? q.column < op.column : ( q.tri != op.tri ? q.tri < op.tri : q.span < op.span );
            if ( !ascending ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, op.column, op.tri ) ); }
        }
        const uint32_t count = e->cols[op.column].count[op.tri];
        if ( op.add ? op.span > count : op.span >= count ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.span, count ) ); }
        uint32_t vertices[3]; TVTriangle( *e->t, op.column, op.tri, vertices );
        for ( uint32_t k = 0; k < 3; ++k ) {
            if ( op.lo[k] > op.hi[k] ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_ORDER, vertices[k], -1 ) ); }
            if ( op.add && op.material[k] >= e->t->numMaterials ) {
                return E7Fail( d, BADINPUT, E7Diag( e, DIAG_MATERIAL, op.material[k], e->t->numMaterials ) );
            }
        }
    }
    E7Work w; Diag first{};
    status = E7BatchRun( e, ops, n, stroke, UINT32_MAX, nullptr, nullptr, true, &w, &first );
    if ( status != OK ) { return E7Fail( d, status, first ); }
    return OK;
}

}}} // namespace exact::terrain::detail
namespace exact { namespace terrain {
// Public forms (director's fix round; rev R; round 2 without p and approx). Ex: the forms with a diagnostic (may be
// null). Every successful return leaves a tile Validate accepts.
inline Status CarveIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                               uint32_t strokeId, Diag* d ) {
    return detail::E7CarveIntervalEx( e, column, tri, lo, hi, strokeId, d );
}
inline Status AddIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             const uint16_t material[3], uint32_t strokeId, Diag* d ) {
    return detail::E7AddIntervalEx( e, column, tri, lo, hi, material, strokeId, d );
}
inline Status PinchVerticesEx( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask,
                               uint32_t strokeId, Diag* d ) {
    return detail::E7PinchVerticesEx( e, column, tri, span, vertexMask, strokeId, d );
}
inline Status PinchVertices( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask, uint32_t strokeId, Diag* d ) {
    return PinchVerticesEx( e, column, tri, span, vertexMask, strokeId, d );
}
inline Status DetachColumnsEx( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t strokeId, Diag* d ) {
    return detail::E7DetachColumnsEx( e, columns, n, strokeId, d );
}
inline Status CanonicalizeEx( TileEdit* e, Diag* d ) { return detail::E7CanonicalizeEx( e, d ); }
// CR3-4: one stroke's interval edits on one tile, ops strictly ascending by (column, tri, span); one input and one final
// Validate; atomic.
inline Status ApplyIntervalsEx( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t strokeId, Diag* d ) {
    return detail::E7ApplyIntervalsEx( e, ops, n, strokeId, d );
}
inline Status CarveInterval( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             uint32_t stroke, Diag* d ) {
    return CarveIntervalEx( e, column, tri, lo, hi, stroke, d );
}
inline Status AddInterval( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                           uint16_t material[3], uint32_t stroke, Diag* d ) {
    return AddIntervalEx( e, column, tri, lo, hi, material, stroke, d );
}
inline Status DetachColumns( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t stroke ) {
    return DetachColumnsEx( e, columns, n, stroke, nullptr );
}
inline Status Canonicalize( TileEdit* e ) { return CanonicalizeEx( e, nullptr ); }
}}
#endif // EXACT_PART_T7_EDIT_H

// ExactTerrain part XSplit -- the crossing-trace split (M2.12, Astra 2; plan rev R section 3.3). Derivation and deliberate
// skips: stages/2C-2/replan/astra-2/ASSUMPTIONS.md. Detail only: WP2.10 calls XSplitTriangle from FoldTile behind
// terrain_xsplit (default 0, rev R section 4).
#ifndef EXACT_PART_XSPLIT_H
#define EXACT_PART_XSPLIT_H

#include <cstdint>
#include <cstddef>

namespace exact {
namespace terrain {
namespace detail {

struct XLine { int32_t h0, h1; };
// Geometry is one undisplaced TC3 triangle. Each other[k] contains only the
// cap traces of the single opposite TC4-valid triangle, in arbitrary order;
// crossing traces within that set are invalid input (caller precondition).
struct XTriIn {
    int64_t vx[3], vy[3];
    uint32_t numSpans;
    const int32_t ( *bot )[3];
    const int32_t ( *top )[3];
    // Optional pairs [2*span + TOP(0)/BOTTOM(1)]; both pointers or neither.
    const Plane* capKey;
    const int8_t* capOrient;
    uint32_t numOther[3];
    const XLine* other[3];
};

struct XRat { int64_t p, q; };
struct XPoint { int64_t x, y, w; }; // reduced homogeneous XY; w positive
struct XSide { Plane key; int32_t orient, role, buried; };
// The old TC9 uint8 piece rank is insufficient: 16-span stress gives 512
// pieces per span. The integrating fold must use at least a uint16 rank.
struct XPiece {
    uint32_t span, numSides;
    XPoint vertex[3];
    int32_t latticeFace[3];       // footprint edge i -> (i+1)%3; -1 is a cut
    XSide side[5];               // sorted TC7: role, key, orientation
};
struct XStats {
    uint32_t activeFaces, crossings, distinct, accepted, skipped;
    uint32_t skipDen, skipDistance, skipHeight;
};
constexpr uint32_t X_MAX_SPANS = 16;
constexpr uint32_t X_MAX_LINES = 32;
constexpr uint32_t X_MAX_CROSSINGS = X_MAX_LINES * X_MAX_LINES;
constexpr uint32_t X_MAX_PIECES = X_MAX_SPANS * ( 3 * X_MAX_CROSSINGS + 3 );
struct XScratch {
    XRat candidate[X_MAX_CROSSINGS];
    XRat accepted[3][X_MAX_CROSSINGS]; // canonical face direction, ascending
    uint32_t numAccepted[3];
    XLine lines[2 * X_MAX_LINES];
};

inline int64_t XAbs( int64_t v ) { return v < 0 ? -v : v; }
inline XRat XFraction( int64_t p, int64_t q ) {
    if ( q < 0 ) { p = -p; q = -q; }
    const int64_t g = static_cast<int64_t>( exact::detail::Gcd64(
        exact::detail::AbsU64( p ), static_cast<uint64_t>( q ) ) );
    return { p / g, q / g };
}
inline XPoint XReducePoint( int64_t x, int64_t y, int64_t w ) {
    const int64_t g = static_cast<int64_t>( exact::detail::Gcd64(
        exact::detail::Gcd64( exact::detail::AbsU64( x ), exact::detail::AbsU64( y ) ),
        static_cast<uint64_t>( w ) ) );
    return { x / g, y / g, w / g };
}
inline bool XRatLess( const XRat& a, const XRat& b ) {
    return a.p * b.q < b.p * a.q; // operands below 2^17, product below 2^34
}
inline bool XForward( const XTriIn& in, uint32_t k ) {
    const uint32_t j = ( k + 1 ) % 3;
    return in.vy[k] < in.vy[j] || ( in.vy[k] == in.vy[j] && in.vx[k] < in.vx[j] );
}
inline bool XFarEnough( XRat a, XRat b, int64_t length2 ) {
    // The numerator and denominator are below 2^34; the final product <2^87.
    const int64_t n = a.p * b.q - b.p * a.q, d = a.q * b.q;
    bool overflow = false;
    const I128 square = exact::Mul( n, n );
    const I128 lhs = exact::detail::MulI64( square, 4 * length2, &overflow );
    return !overflow && exact::Cmp( lhs, exact::Mul( d, d ) ) >= 0;
}

inline Status XValidateInput( const XTriIn& in ) {
    if ( in.numSpans > X_MAX_SPANS || ( in.numSpans != 0 && ( in.bot == nullptr || in.top == nullptr ) ) ||
        ( ( in.capKey == nullptr ) != ( in.capOrient == nullptr ) ) ) { return BADINPUT; }
    int64_t minx = in.vx[0], maxx = in.vx[0], miny = in.vy[0], maxy = in.vy[0];
    for ( uint32_t v = 0; v < 3; ++v ) {
        if ( !exact::detail::PointBudget( { in.vx[v], in.vy[v], 0 } ) ) { return OUT_OF_RANGE; }
        if ( XAbs( in.vx[v] ) > 131072 || XAbs( in.vy[v] ) > 131072 ) { return OUT_OF_RANGE; }
        if ( in.vx[v] < minx ) { minx = in.vx[v]; }
        if ( in.vx[v] > maxx ) { maxx = in.vx[v]; }
        if ( in.vy[v] < miny ) { miny = in.vy[v]; }
        if ( in.vy[v] > maxy ) { maxy = in.vy[v]; }
    }
    const int64_t step = maxx - minx;
    if ( ( step != 128 && step != 256 ) || maxy - miny != step || minx % step != 0 || miny % step != 0 ) {
        return BADINPUT;
    }
    for ( uint32_t v = 0; v < 3; ++v ) {
        if ( ( in.vx[v] != minx && in.vx[v] != maxx ) || ( in.vy[v] != miny && in.vy[v] != maxy ) ) {
            return BADINPUT;
        }
    }
    const int64_t det = ( in.vx[1] - in.vx[0] ) * ( in.vy[2] - in.vy[0] ) -
        ( in.vy[1] - in.vy[0] ) * ( in.vx[2] - in.vx[0] );
    if ( det != step * step ) { return BADINPUT; }
    for ( uint32_t s = 0; s < in.numSpans; ++s ) {
        int64_t maxThickness = 0;
        for ( uint32_t v = 0; v < 3; ++v ) {
            if ( XAbs( in.bot[s][v] ) >= ( INT64_C(1) << 18 ) ||
                XAbs( in.top[s][v] ) >= ( INT64_C(1) << 18 ) ) { return OUT_OF_RANGE; }
            const int64_t h = static_cast<int64_t>( in.top[s][v] ) - in.bot[s][v];
            if ( h < 0 || ( s != 0 && in.top[s - 1][v] > in.bot[s][v] ) ) { return BADINPUT; }
            if ( h > maxThickness ) { maxThickness = h; }
            for ( uint32_t j = 0; j < v; ++j ) {
                if ( XAbs( static_cast<int64_t>( in.bot[s][v] ) - in.bot[s][j] ) > 65535 ||
                    XAbs( static_cast<int64_t>( in.top[s][v] ) - in.top[s][j] ) > 65535 ) { return OUT_OF_RANGE; }
            }
        }
        if ( maxThickness < 4 ) { return BADINPUT; }
    }
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( in.numOther[k] > X_MAX_LINES || ( in.numOther[k] != 0 && in.other[k] == nullptr ) ) { return BADINPUT; }
        for ( uint32_t j = 0; j < in.numOther[k]; ++j ) {
            const XLine& l = in.other[k][j];
            if ( XAbs( l.h0 ) >= ( INT64_C(1) << 18 ) || XAbs( l.h1 ) >= ( INT64_C(1) << 18 ) ||
                XAbs( static_cast<int64_t>( l.h1 ) - l.h0 ) > 65535 ) { return OUT_OF_RANGE; }
        }
    }
    return OK;
}

inline void XChooseFace( const XTriIn& in, uint32_t k, XScratch* scratch, XStats* stats ) {
    const uint32_t j = ( k + 1 ) % 3;
    const bool forward = XForward( in, k );
    const uint32_t a = forward ? k : j, b = forward ? j : k;
    uint32_t nl = 0;
    for ( uint32_t s = 0; s < in.numSpans; ++s ) {
        scratch->lines[nl++] = { in.bot[s][a], in.bot[s][b] };
        scratch->lines[nl++] = { in.top[s][a], in.top[s][b] };
    }
    const uint32_t own = nl;
    for ( uint32_t l = 0; l < in.numOther[k]; ++l ) {
        const XLine& line = in.other[k][l];
        scratch->lines[nl++] = forward ? line : XLine{ line.h1, line.h0 };
    }
    uint32_t count = 0;
    for ( uint32_t l = 0; l < own; ++l ) {
        for ( uint32_t m = own; m < nl; ++m ) {
            const int64_t d0 = static_cast<int64_t>( scratch->lines[l].h0 ) - scratch->lines[m].h0;
            const int64_t d1 = static_cast<int64_t>( scratch->lines[l].h1 ) - scratch->lines[m].h1;
            if ( ( d0 < 0 && d1 > 0 ) || ( d0 > 0 && d1 < 0 ) ) {
                ++stats->crossings;
                scratch->candidate[count++] = XFraction( d0, d0 - d1 );
            }
        }
    }
    for ( uint32_t i = 1; i < count; ++i ) {
        const XRat value = scratch->candidate[i];
        uint32_t at = i;
        while ( at != 0 && XRatLess( value, scratch->candidate[at - 1] ) ) {
            scratch->candidate[at] = scratch->candidate[at - 1]; --at;
        }
        scratch->candidate[at] = value;
    }
    const int64_t dx = in.vx[j] - in.vx[k], dy = in.vy[j] - in.vy[k];
    const int64_t length2 = dx * dx + dy * dy;
    XRat last = { 0, 1 };
    scratch->numAccepted[k] = 0;
    for ( uint32_t i = 0; i < count; ++i ) {
        const XRat t = scratch->candidate[i];
        if ( i != 0 && t.p == scratch->candidate[i - 1].p && t.q == scratch->candidate[i - 1].q ) { continue; }
        ++stats->distinct;
        if ( t.q % 3 == 0 ) { ++stats->skipDen; ++stats->skipped; continue; }
        if ( !XFarEnough( t, { 0, 1 }, length2 ) || !XFarEnough( t, { 1, 1 }, length2 ) ||
            !XFarEnough( t, last, length2 ) ) { ++stats->skipDistance; ++stats->skipped; continue; }
        bool close = false;
        for ( uint32_t l = 0; l < nl && !close; ++l ) {
            const int64_t lh = scratch->lines[l].h0 * t.q +
                ( static_cast<int64_t>( scratch->lines[l].h1 ) - scratch->lines[l].h0 ) * t.p;
            for ( uint32_t m = 0; m < l; ++m ) {
                const int64_t mh = scratch->lines[m].h0 * t.q +
                    ( static_cast<int64_t>( scratch->lines[m].h1 ) - scratch->lines[m].h0 ) * t.p;
                if ( lh != mh && 2 * XAbs( lh - mh ) < t.q ) { close = true; break; }
            }
        }
        if ( close ) { ++stats->skipHeight; ++stats->skipped; continue; }
        scratch->accepted[k][scratch->numAccepted[k]++] = t;
        ++stats->accepted;
        last = t;
    }
    if ( scratch->numAccepted[k] != 0 ) { ++stats->activeFaces; }
}

inline XPoint XVertex( const XTriIn& in, uint32_t v ) { return { in.vx[v], in.vy[v], 1 }; }
inline XPoint XBoundaryPoint( const XTriIn& in, uint32_t k, uint32_t i, const XScratch& scratch ) {
    const uint32_t j = ( k + 1 ) % 3, count = scratch.numAccepted[k];
    if ( i == 0 ) { return XVertex( in, k ); }
    if ( i == count + 1 ) { return XVertex( in, j ); }
    const bool forward = XForward( in, k );
    XRat t = scratch.accepted[k][forward ? i - 1 : count - i];
    if ( !forward ) { t.p = t.q - t.p; }
    return XReducePoint( in.vx[k] * t.q + ( in.vx[j] - in.vx[k] ) * t.p,
        in.vy[k] * t.q + ( in.vy[j] - in.vy[k] ) * t.p, t.q );
}
inline int XFindFace( const XTriIn& in, const XPoint& a, const XPoint& b ) {
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t j = ( k + 1 ) % 3;
        const int64_t dx = in.vx[j] - in.vx[k], dy = in.vy[j] - in.vy[k];
        if ( dx * ( a.y - in.vy[k] * a.w ) == dy * ( a.x - in.vx[k] * a.w ) &&
            dx * ( b.y - in.vy[k] * b.w ) == dy * ( b.x - in.vx[k] * b.w ) ) { return static_cast<int>( k ); }
    }
    return -1;
}
inline int64_t XThicknessNumer( const XTriIn& in, uint32_t s, const XPoint& p ) {
    const int64_t dx1 = in.vx[1] - in.vx[0], dy1 = in.vy[1] - in.vy[0];
    const int64_t dx2 = in.vx[2] - in.vx[0], dy2 = in.vy[2] - in.vy[0];
    const int64_t det = dx1 * dy2 - dy1 * dx2;
    const int64_t x = p.x - in.vx[0] * p.w, y = p.y - in.vy[0] * p.w;
    const int64_t h0 = static_cast<int64_t>( in.top[s][0] ) - in.bot[s][0];
    const int64_t h1 = static_cast<int64_t>( in.top[s][1] ) - in.bot[s][1];
    const int64_t h2 = static_cast<int64_t>( in.top[s][2] ) - in.bot[s][2];
    return h0 * det * p.w + ( h1 - h0 ) * ( x * dy2 - y * dx2 ) + ( h2 - h0 ) * ( dx1 * y - dy1 * x );
}
inline bool XPlaneEqual( const Plane& a, const Plane& b ) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}
inline bool XSideLess( const XSide& a, const XSide& b ) {
    if ( a.role != b.role ) { return a.role < b.role; }
    if ( a.key.a != b.key.a ) { return a.key.a < b.key.a; }
    if ( a.key.b != b.key.b ) { return a.key.b < b.key.b; }
    if ( a.key.c != b.key.c ) { return a.key.c < b.key.c; }
    if ( a.key.d != b.key.d ) { return a.key.d < b.key.d; }
    return a.orient < b.orient;
}
inline Status XMakePiece( const XTriIn& in, uint32_t s, const XPoint p[3], const Plane caps[2], XPiece* out ) {
    XPiece piece = {};
    piece.span = s;
    piece.numSides = 2;
    piece.side[0] = { caps[0], 1, 0, 0 };
    piece.side[1] = { caps[1], -1, 1, 0 };
    for ( uint32_t e = 0; e < 3; ++e ) {
        piece.vertex[e] = p[e];
        const XPoint& a = p[e];
        const XPoint& b = p[( e + 1 ) % 3];
        const int k = XFindFace( in, a, b );
        piece.latticeFace[e] = k;
        if ( XThicknessNumer( in, s, a ) == 0 && XThicknessNumer( in, s, b ) == 0 ) { continue; }
        XSide side = {};
        const I128 aa = exact::detail::Sub( exact::Mul( b.y, a.w ), exact::Mul( a.y, b.w ) );
        const I128 bb = exact::detail::Sub( exact::Mul( a.x, b.w ), exact::Mul( b.x, a.w ) );
        const I128 dd = exact::detail::Sub( exact::Mul( a.x, b.y ), exact::Mul( a.y, b.x ) );
        int orient = 0;
        const Status status = exact::detail::CanonPlane( aa, bb, exact::detail::FromI64( 0 ), dd, &side.key, &orient );
        if ( status != OK ) { return status; }
        if ( XAbs( side.key.a ) >= ( INT64_C(1) << 18 ) || XAbs( side.key.b ) >= ( INT64_C(1) << 18 ) ) {
            return OUT_OF_RANGE;
        }
        side.orient = orient;
        side.role = k < 0 ? 5 : 2 + k;
        side.buried = k < 0 ? 1 : 0;
        piece.side[piece.numSides++] = side;
    }
    for ( uint32_t i = 1; i < piece.numSides; ++i ) {
        const XSide side = piece.side[i];
        uint32_t at = i;
        while ( at != 0 && XSideLess( side, piece.side[at - 1] ) ) {
            piece.side[at] = piece.side[at - 1]; --at;
        }
        piece.side[at] = side;
    }
    *out = piece;
    return OK;
}

// Caller owns scratch/output. On CAPACITY no pieces are written; *numPieces is
// the required capacity. On other failure numPieces=0 (partial pieces invalid).
// stats and accepted abscissae are available after a successful face pass.
inline Status XSplitTriangle( const XTriIn& in, XScratch* scratch, XPiece* out, uint32_t maxPieces,
                             uint32_t* numPieces, XStats* stats ) {
    if ( scratch == nullptr || numPieces == nullptr || stats == nullptr || ( maxPieces != 0 && out == nullptr ) ) {
        return BADINPUT;
    }
    *numPieces = 0;
    *stats = {};
    for ( uint32_t k = 0; k < 3; ++k ) { scratch->numAccepted[k] = 0; }
    const Status valid = XValidateInput( in );
    if ( valid != OK ) { return valid; }
    for ( uint32_t k = 0; k < 3; ++k ) { XChooseFace( in, k, scratch, stats ); }
    const uint32_t cells = stats->activeFaces == 0 ? 1 : stats->accepted + ( stats->activeFaces == 1 ? 1 : 3 );
    const uint32_t required = cells * in.numSpans;
    if ( required > maxPieces ) { *numPieces = required; return CAPACITY; }
    uint32_t produced = 0;
    for ( uint32_t s = 0; s < in.numSpans; ++s ) {
        Plane caps[2];
        for ( uint32_t cap = 0; cap < 2; ++cap ) {
            const int32_t* h = cap == 0 ? in.top[s] : in.bot[s];
            const Point p0 = { in.vx[0], in.vy[0], h[0] };
            const Point p1 = { in.vx[1], in.vy[1], h[1] };
            const Point p2 = { in.vx[2], in.vy[2], h[2] };
            int orient = 0;
            Status status = PlaneFromPoints( p0, p1, p2, &caps[cap], &orient );
            if ( status != OK ) { return status; }
            if ( in.capKey != nullptr && ( !XPlaneEqual( in.capKey[2 * s + cap], caps[cap] ) ||
                in.capOrient[2 * s + cap] != ( cap == 0 ? 1 : -1 ) ) ) { return BADINPUT; }
            Triple triple;
            status = CanonicalTriple( caps[cap], cap == 0 ? 1 : -1, &triple );
            if ( status != OK ) { return status; }
        }
        if ( stats->activeFaces == 0 ) {
            const XPoint p[3] = { XVertex( in, 0 ), XVertex( in, 1 ), XVertex( in, 2 ) };
            const Status status = XMakePiece( in, s, p, caps, &out[produced++] );
            if ( status != OK ) { return status; }
        } else if ( stats->activeFaces == 1 ) {
            uint32_t k = 0;
            while ( scratch->numAccepted[k] == 0 ) { ++k; }
            for ( uint32_t i = 0; i <= scratch->numAccepted[k]; ++i ) {
                const XPoint p[3] = { XBoundaryPoint( in, k, i, *scratch ),
                    XBoundaryPoint( in, k, i + 1, *scratch ), XVertex( in, ( k + 2 ) % 3 ) };
                const Status status = XMakePiece( in, s, p, caps, &out[produced++] );
                if ( status != OK ) { return status; }
            }
        } else {
            const XPoint center = XReducePoint( in.vx[0] + in.vx[1] + in.vx[2], in.vy[0] + in.vy[1] + in.vy[2], 3 );
            for ( uint32_t k = 0; k < 3; ++k ) {
                for ( uint32_t i = 0; i <= scratch->numAccepted[k]; ++i ) {
                    const XPoint p[3] = { center, XBoundaryPoint( in, k, i, *scratch ), XBoundaryPoint( in, k, i + 1, *scratch ) };
                    const Status status = XMakePiece( in, s, p, caps, &out[produced++] );
                    if ( status != OK ) { return status; }
                }
            }
        }
    }
    *numPieces = produced;
    return OK;
}

} // namespace detail
} // namespace terrain
} // namespace exact
#endif // EXACT_PART_XSPLIT_H

// M2.11: raw prisms, opposite-edge coverage, ordered whole-map emission.
#ifndef EXACT_PART_T3M_FOLDMAP_H
#define EXACT_PART_T3M_FOLDMAP_H
#include <cstdint>
#include <cstddef>

namespace exact { namespace terrain {
// Entries are first-emission indices. The caller owns both arrays; cap is a power
// of two and should be >=2*max. A full table returns CAPACITY, never loops forever.
struct PlaneTable { Plane* planes; uint32_t count, max; uint32_t* hashSlots; uint32_t cap; };
namespace detail {
inline bool MKeyEqual( const Plane& a, const Plane& b ) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}
inline uint32_t MKeyHash( const Plane& p ) {
    // Only bucket placement uses modulo-2^64 arithmetic; output order is unaffected.
    uint64_t h = UINT64_C(1469598103934665603);
    const int64_t v[4] = { p.a, p.b, p.c, p.d };
    for ( uint32_t k = 0; k < 4; ++k ) {
        uint64_t x = uint64_t( v[k] ); x ^= x >> 30; x *= UINT64_C(0xbf58476d1ce4e5b9);
        x ^= x >> 27; x *= UINT64_C(0x94d049bb133111eb); h ^= x ^ ( x >> 31 );
        h *= UINT64_C(1099511628211);
    }
    return uint32_t( h ^ ( h >> 32 ) );
}
inline uint32_t MPow2( uint64_t need ) {
    uint32_t n = 1;
    while ( n < need && n < ( UINT32_C(1) << 31 ) ) { n <<= 1; }
    return n < need ? 0 : n;
}
struct MArena {
    unsigned char* data; size_t bytes;
    template<class T> T* Take( size_t n ) {
        const uintptr_t p = reinterpret_cast<uintptr_t>( data );
        const size_t pad = size_t( ( 0 - p ) & ( alignof( T ) - 1 ) );
        if ( n > SIZE_MAX / sizeof( T ) || pad > bytes || n * sizeof( T ) > bytes - pad ) { return nullptr; }
        T* result = reinterpret_cast<T*>( data + pad );
        data += pad + n * sizeof( T ); bytes -= pad + n * sizeof( T ); return result;
    }
};
inline void MReset( FoldOut* out ) {
    if ( out ) { out->numPlanes = out->numSides = out->numBrushes = out->numTiles = 0;
                 out->xFaces = out->xCrossings = out->xAccepted = out->xSkipped = out->xPieces = 0; }
}
inline bool MOutValid( const FoldOut* out ) {
    return out && ( out->maxPlanes == 0 || out->planes ) && ( out->maxSides == 0 || out->sides ) &&
        ( out->maxBrushes == 0 || out->brushes );
}
struct MCache { uint32_t side[2]; };
struct MPrism { Plane key[5]; Point point[6]; int8_t orient[5]; uint8_t present; };
inline Status MBuildPrism( const Tile& tile, const Span& span, MPrism* prism ) {
    prism->present = 3;
    for ( uint32_t k = 0; k < 6; ++k ) {
        const Sample& sample = tile.samples[span.sample[k]];
        prism->point[k] = Point{ int64_t( tile.origin[0] ) + sample.x, int64_t( tile.origin[1] ) + sample.y,
            int64_t( tile.origin[2] ) + sample.z };
    }
    for ( uint32_t role = 0; role < 5; ++role ) {
        int orient = 0; Status status = OK;
        if ( role < 2 ) {
            const uint32_t base = role == ROLE_TOP ? 3 : 0;
            status = PlaneFromPoints( prism->point[base], prism->point[base + 1], prism->point[base + 2], &prism->key[role], &orient );
            orient = role == ROLE_TOP ? 1 : -1;
        } else {
            const uint32_t k = role - ROLE_SIDE0, j = ( k + 1 ) % 3;
            const Point* point = prism->point;
            if ( point[k].z == point[k + 3].z && point[j].z == point[j + 3].z ) { continue; }
            const int64_t a = point[j].y - point[k].y, b = point[k].x - point[j].x;
            status = exact::detail::CanonPlane( exact::detail::FromI64( a ), exact::detail::FromI64( b ),
                exact::detail::FromI64( 0 ), exact::detail::FromI64( a * point[k].x + b * point[k].y ), &prism->key[role], &orient );
            prism->present |= uint8_t( 1u << role );
        }
        if ( status != OK ) { return status; } prism->orient[role] = int8_t( orient );
    }
    return OK;
}
// The opposite triangle is determined by lattice topology, never by a search of
// all map spans. Only its column and two samples per cap of its spans are read.
struct MOpposite { uint32_t tile, column, tri, a, b; };
inline MOpposite MOppositeEdge( const Tile* tiles, const TileIndex& ix, uint32_t ti,
                               uint32_t column, uint32_t tri, uint32_t edge, const uint32_t v[3] ) {
    const Tile& tile = tiles[ti]; const int32_t n = 1024 / tile.step;
    const uint32_t va = v[edge], vb = v[( edge + 1 ) % 3], vc = v[( edge + 2 ) % 3];
    int32_t ax = int32_t( va % uint32_t( n + 1 ) ), ay = int32_t( va / uint32_t( n + 1 ) );
    int32_t bx = int32_t( vb % uint32_t( n + 1 ) ), by = int32_t( vb / uint32_t( n + 1 ) );
    int32_t cx = int32_t( column % uint32_t( n ) ), cy = int32_t( column / uint32_t( n ) );
    uint32_t oi = ti;
    if ( ax != bx && ay != by ) { /* The opposite triangle remains in this column. */ }
    else if ( ay == by ) { cx = ax < bx ? ax : bx; cy = ay - ( int32_t( vc / uint32_t( n + 1 ) ) > ay ); }
    else { cx = ax - ( int32_t( vc % uint32_t( n + 1 ) ) > ax ); cy = ay < by ? ay : by; }
    int32_t dx = 0, dy = 0;
    if ( cx < 0 ) { dx = -1; } else if ( cx >= n ) { dx = 1; }
    if ( cy < 0 ) { dy = -1; } else if ( cy >= n ) { dy = 1; }
    if ( dx || dy ) {
        oi = MapFindTile( ix, int64_t( tile.origin[0] ) + dx * 1024, int64_t( tile.origin[1] ) + dy * 1024 );
        if ( oi == UINT32_MAX ) { return MOpposite{ UINT32_MAX, 0, 0, 0, 0 }; }
        cx -= dx * n; cy -= dy * n; ax -= dx * n; bx -= dx * n; ay -= dy * n; by -= dy * n;
    }
    const uint32_t oc = uint32_t( cy * n + cx );
    const uint32_t a = uint32_t( ay * ( n + 1 ) + ax ), b = uint32_t( by * ( n + 1 ) + bx );
    for ( uint32_t ot = 0; ot < 2; ++ot ) {
        if ( oi == ti && oc == column && ot == tri ) { continue; }
        uint32_t ov[3]; TVTriangle( tiles[oi], oc, ot, ov );
        uint32_t ia = 3, ib = 3;
        for ( uint32_t k = 0; k < 3; ++k ) { if ( ov[k] == a ) { ia = k; } if ( ov[k] == b ) { ib = k; } }
        if ( ia < 3 && ib < 3 ) { return MOpposite{ oi, oc, ot, ia, ib }; }
    }
    return MOpposite{ UINT32_MAX, 0, 0, 0, 0 };
}
inline void MLine( const Tile& tile, const Span& s, uint32_t a, uint32_t b, uint32_t cap, int64_t z[2] ) {
    z[0] = int64_t( tile.origin[2] ) + tile.samples[s.sample[a + cap * 3]].z;
    z[1] = int64_t( tile.origin[2] ) + tile.samples[s.sample[b + cap * 3]].z;
}
inline bool MContains( const int64_t lo[2], const int64_t hi[2], const int64_t bottom[2], const int64_t top[2] ) {
    return lo[0] <= bottom[0] && lo[1] <= bottom[1] && hi[0] >= top[0] && hi[1] >= top[1];
}
inline bool MCovered( const Tile* tiles, const MOpposite& opposite, const int64_t bottom[2], const int64_t top[2] ) {
    if ( opposite.tile == UINT32_MAX ) { return false; }
    const Tile& t = tiles[opposite.tile]; const Column& c = t.cols[opposite.column];
    int64_t lo[2] = {}, hi[2] = {}; bool active = false;
    for ( uint32_t k = 0; k < c.count[opposite.tri]; ++k ) {
        const Span& s = t.spans[c.first[opposite.tri] + k]; int64_t b[2], h[2];
        MLine( t, s, opposite.a, opposite.b, 0, b ); MLine( t, s, opposite.a, opposite.b, 1, h );
        // Under I5 a nonidentical gap is positive throughout the open edge. A
        // positive-area affine side cannot cross it while remaining covered.
        if ( active && ( b[0] != hi[0] || b[1] != hi[1] ) ) {
            if ( MContains( lo, hi, bottom, top ) ) { return true; } active = false;
        }
        if ( !active ) { lo[0] = b[0]; lo[1] = b[1]; active = true; }
        hi[0] = h[0]; hi[1] = h[1];
    }
    return active && MContains( lo, hi, bottom, top );
}
// WP2.10: MCovered over the part [ta, tb] of the face (t = p / q from the face's vertex k to k + 1, q > 0): every line
// is affine, so a merged band that holds the side's bottom and top at both ends holds it over the part. Two opposite
// spans merge where the lower one's top and the upper one's bottom are equal at both ends (then on the whole part).
// Values are scaled by each end's q: |z| < 2^18, q < 2^26, so every product stays below 2^45.
inline int64_t MAt( const int64_t z[2], int64_t p, int64_t q ) { return z[0] * q + ( z[1] - z[0] ) * p; }
inline bool MCoveredPart( const Tile* tiles, const MOpposite& opposite, const int64_t bottom[2], const int64_t top[2],
                          int64_t pa, int64_t qa, int64_t pb, int64_t qb ) {
    if ( opposite.tile == UINT32_MAX ) { return false; }
    const Tile& t = tiles[opposite.tile]; const Column& c = t.cols[opposite.column];
    const int64_t want[2][2] = { { MAt( bottom, pa, qa ), MAt( bottom, pb, qb ) }, { MAt( top, pa, qa ), MAt( top, pb, qb ) } };
    int64_t lo[2] = {}, hi[2] = {}; bool active = false;
    for ( uint32_t k = 0; k < c.count[opposite.tri]; ++k ) {
        const Span& s = t.spans[c.first[opposite.tri] + k]; int64_t b[2], h[2];
        MLine( t, s, opposite.a, opposite.b, 0, b ); MLine( t, s, opposite.a, opposite.b, 1, h );
        const int64_t bs[2] = { MAt( b, pa, qa ), MAt( b, pb, qb ) }, hs[2] = { MAt( h, pa, qa ), MAt( h, pb, qb ) };
        if ( active && ( bs[0] != hi[0] || bs[1] != hi[1] ) ) {
            if ( lo[0] <= want[0][0] && lo[1] <= want[0][1] && hi[0] >= want[1][0] && hi[1] >= want[1][1] ) { return true; }
            active = false;
        }
        if ( !active ) { lo[0] = bs[0]; lo[1] = bs[1]; active = true; }
        hi[0] = hs[0]; hi[1] = hs[1];
    }
    return active && lo[0] <= want[0][0] && lo[1] <= want[0][1] && hi[0] >= want[1][0] && hi[1] >= want[1][1];
}
// The position of a piece vertex on the lattice edge k of in, as t = *p / *q from vx[k], vy[k] (q > 0).
inline void MEdgeT( const XTriIn& in, uint32_t k, const XPoint& v, int64_t* p, int64_t* q ) {
    const uint32_t j = ( k + 1 ) % 3; const int64_t dx = in.vx[j] - in.vx[k], dy = in.vy[j] - in.vy[k];
    if ( dx != 0 ) { *p = v.x - in.vx[k] * v.w; *q = dx * v.w; } else { *p = v.y - in.vy[k] * v.w; *q = dy * v.w; }
    if ( *q < 0 ) { *p = -*p; *q = -*q; }
}
inline bool MTileLess( const Tile* t, uint32_t a, uint32_t b ) {
    return t[a].origin[1] < t[b].origin[1] || ( t[a].origin[1] == t[b].origin[1] && t[a].origin[0] < t[b].origin[0] );
}
inline void MSortTiles( const Tile* t, uint32_t* order, uint32_t n ) {
    for ( uint32_t i = 0; i < n; ++i ) { order[i] = i; }
    // n<=4096; insertion order is already sorted for the usual row-major map.
    for ( uint32_t i = 1; i < n; ++i ) {
        const uint32_t item = order[i]; uint32_t j = i;
        while ( j && MTileLess( t, item, order[j - 1] ) ) { order[j] = order[j - 1]; --j; } order[j] = item;
    }
}
} // namespace detail

inline Status InitPlaneTable( PlaneTable* table ) {
    if ( !table || !table->hashSlots || !table->cap || ( table->cap & ( table->cap - 1 ) ) ||
         ( table->max && !table->planes ) ) { return BADINPUT; }
    table->count = 0; for ( uint32_t i = 0; i < table->cap; ++i ) { table->hashSlots[i] = UINT32_MAX; } return OK;
}
inline Status InternPlane( PlaneTable* table, const Plane& key, uint32_t* index ) {
    if ( !table || !index || !table->hashSlots || !table->cap || ( table->cap & ( table->cap - 1 ) ) ||
         table->count > table->max || ( table->max && !table->planes ) ) { return BADINPUT; }
    uint32_t slot = detail::MKeyHash( key ) & ( table->cap - 1 );
    for ( uint32_t probes = 0; probes < table->cap; ++probes ) {
        const uint32_t old = table->hashSlots[slot];
        if ( old == UINT32_MAX ) {
            if ( table->count == table->max ) { return CAPACITY; }
            *index = table->count++; table->planes[*index] = key; table->hashSlots[slot] = *index; return OK;
        }
        if ( old >= table->count ) { return BADINPUT; }
        if ( detail::MKeyEqual( table->planes[old], key ) ) { *index = old; return OK; }
        slot = ( slot + 1 ) & ( table->cap - 1 );
    }
    return CAPACITY;
}

inline size_t FoldTileScratchBytes( const Tile& t ) {
    const uint64_t keys = uint64_t( t.numSpans ) * 5; const uint32_t cap = detail::MPow2( keys * 2 + 1 );
    if ( !cap || keys > SIZE_MAX / sizeof( detail::MCache ) ) { return SIZE_MAX; }
    const uint64_t bytes = uint64_t( cap ) * sizeof( uint32_t ) + keys * sizeof( detail::MCache ) + 16;
    return bytes > SIZE_MAX ? SIZE_MAX : size_t( bytes );
}
inline size_t FoldTileScratchBytesX( const Tile& t, uint32_t maxPieces, uint32_t maxKeys ) {
    const uint64_t base = uint64_t( t.numSpans ) * 5, keys = maxKeys > base ? maxKeys : base;
    const uint32_t cap = detail::MPow2( keys * 2 + 1 );
    if ( !cap || keys > SIZE_MAX / sizeof( detail::MCache ) ) { return SIZE_MAX; }
    const uint64_t bytes = uint64_t( cap ) * sizeof( uint32_t ) + keys * sizeof( detail::MCache ) + 16 +
        sizeof( detail::XScratch ) + 16 + uint64_t( maxPieces ) * sizeof( detail::XPiece ) + 16;
    return bytes > SIZE_MAX ? SIZE_MAX : size_t( bytes );
}
// Requires successful validation of the immutable map and matching index. This
// avoids repeating validation inside every worker. All counts reset on failure.
inline Status FoldTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, const FoldParams& p,
                        void* scratch, size_t bytes, FoldOut* out, Diag* d, uint32_t maxD, uint32_t* numD ) {
    detail::MReset( out ); if ( numD ) { *numD = 0; }
    if ( !numD || !t || i >= n || !detail::MapIndexMatches( ix, t, n ) || p.xsplit > 1 ||
         ( maxD && !d ) || !detail::MOutValid( out ) || !scratch ) { return BADINPUT; }
    const Tile& tile = t[i]; const size_t need = p.xsplit ? FoldTileScratchBytesX( tile, 1, out->maxPlanes ) : FoldTileScratchBytes( tile );
    if ( need == SIZE_MAX || bytes < need ) { return CAPACITY; }
    if ( tile.numSpans > UINT32_MAX / 5 ) { return CAPACITY; }
    const uint32_t keys = p.xsplit && out->maxPlanes > tile.numSpans * 5 ? out->maxPlanes : tile.numSpans * 5;
    const uint32_t cap = detail::MPow2( uint64_t( keys ) * 2 + 1 );
    detail::MArena arena{ static_cast<unsigned char*>( scratch ), bytes };
    uint32_t* hashSlots = arena.Take<uint32_t>( cap ); detail::MCache* cache = arena.Take<detail::MCache>( keys );
    if ( !hashSlots || !cache ) { return CAPACITY; }
    // WP2.10: the X-split's scratch, then as many pieces as the rest holds (one triangle's at a time)
    detail::XScratch* xscratch = p.xsplit ? arena.Take<detail::XScratch>( 1 ) : nullptr;
    if ( p.xsplit && !xscratch ) { return CAPACITY; }
    const uint32_t maxPieces = p.xsplit ? uint32_t( arena.bytes / sizeof( detail::XPiece ) > UINT32_MAX ? UINT32_MAX :
                                                     arena.bytes / sizeof( detail::XPiece ) ) : 0;
    detail::XPiece* pieces = maxPieces ? arena.Take<detail::XPiece>( maxPieces ) : nullptr;
    if ( p.xsplit && !pieces ) { return CAPACITY; }
    PlaneTable table{ out->planes, 0, out->maxPlanes, hashSlots, cap }; InitPlaneTable( &table );
    for ( uint32_t k = 0; k < keys; ++k ) { cache[k].side[0] = cache[k].side[1] = UINT32_MAX; }
    if ( table.max > keys ) { table.max = keys; }   // the triple cache holds `keys` planes; more is CAPACITY
    const auto failure = [&]( Status status, const Span* s ) {
        detail::MReset( out );
        if ( status != CAPACITY && s ) {
            *numD = 1; if ( maxD ) { d[0] = Diag{ status == OUT_OF_RANGE ? DIAG_OVERFLOW : DIAG_CANONICAL,
                tile.tileId, s->id, 0, s->generation, 0, 0 }; }
        }
        return status;
    };
    for ( uint32_t c = 0; c < tile.numCols; ++c ) { for ( uint32_t tri = 0; tri < 2; ++tri ) {
        const Column& column = tile.cols[c]; if ( !column.count[tri] ) { continue; }
        uint32_t v[3]; detail::TVTriangle( tile, c, tri, v ); detail::MOpposite opposite[3];
        for ( uint32_t k = 0; k < 3; ++k ) { opposite[k] = detail::MOppositeEdge( t, ix, i, c, tri, k, v ); }
        detail::MPrism prisms[TERRAIN_MAX_SPANS_PER_TRI];
        for ( uint32_t sidx = 0; sidx < column.count[tri]; ++sidx ) {
            const Span& s = tile.spans[column.first[tri] + sidx];
            const Status status = detail::MBuildPrism( tile, s, &prisms[sidx] );
            if ( status != OK ) { return failure( status, &s ); }
        }
        // X-split hook, once per triangle: all raw prisms exist, classification
        // has not started. Input is v[3], prisms' bottom/top vertex heights, and
        // each opposite[k]'s bottom/top lines at its endpoint indices a,b.
        // Neighbour lines are gathered by MLine; no third vertex is needed.
        if ( p.xsplit ) {
            // WP2.10: the triangle's spans and its three faces' opposite lines (in this triangle's k -> k + 1 order)
            const uint32_t count = column.count[tri];
            int32_t bot[TERRAIN_MAX_SPANS_PER_TRI][3], top[TERRAIN_MAX_SPANS_PER_TRI][3];
            Plane capKey[2 * TERRAIN_MAX_SPANS_PER_TRI]; int8_t capOrient[2 * TERRAIN_MAX_SPANS_PER_TRI];
            detail::XLine other[3][2 * TERRAIN_MAX_SPANS_PER_TRI];
            detail::XTriIn in{};
            for ( uint32_t k = 0; k < 3; ++k ) { in.vx[k] = prisms[0].point[k].x; in.vy[k] = prisms[0].point[k].y; }
            for ( uint32_t sidx = 0; sidx < count; ++sidx ) {
                for ( uint32_t k = 0; k < 3; ++k ) { bot[sidx][k] = int32_t( prisms[sidx].point[k].z ); top[sidx][k] = int32_t( prisms[sidx].point[k + 3].z ); }
                capKey[2 * sidx] = prisms[sidx].key[ROLE_TOP]; capOrient[2 * sidx] = 1;
                capKey[2 * sidx + 1] = prisms[sidx].key[ROLE_BOTTOM]; capOrient[2 * sidx + 1] = -1;
            }
            in.numSpans = count; in.bot = bot; in.top = top; in.capKey = capKey; in.capOrient = capOrient;
            for ( uint32_t k = 0; k < 3; ++k ) {
                in.numOther[k] = 0; in.other[k] = other[k];
                if ( opposite[k].tile == UINT32_MAX ) { continue; }
                const Tile& ot = t[opposite[k].tile]; const Column& oc = ot.cols[opposite[k].column];
                for ( uint32_t q = 0; q < oc.count[opposite[k].tri]; ++q ) {
                    const Span& os = ot.spans[oc.first[opposite[k].tri] + q]; int64_t z[2];
                    for ( uint32_t which = 0; which < 2; ++which ) {
                        detail::MLine( ot, os, opposite[k].a, opposite[k].b, which, z );
                        other[k][in.numOther[k]++] = detail::XLine{ int32_t( z[0] ), int32_t( z[1] ) };
                    }
                }
            }
            uint32_t numPieces = 0; detail::XStats stats{};
            const Status xs = detail::XSplitTriangle( in, xscratch, pieces, maxPieces, &numPieces, &stats );
            if ( xs == CAPACITY ) { return failure( CAPACITY, nullptr ); }
            if ( xs != OK ) { return failure( xs, &tile.spans[column.first[tri]] ); }
            out->xFaces += stats.activeFaces; out->xCrossings += stats.crossings; out->xAccepted += stats.accepted;
            out->xSkipped += stats.skipped;
            if ( stats.activeFaces ) {
                out->xPieces += numPieces;
                uint32_t pi = 0;
                for ( uint32_t sidx = 0; sidx < count; ++sidx ) {
                    const Span& s = tile.spans[column.first[tri] + sidx]; const detail::MPrism& prism = prisms[sidx];
                    for ( uint16_t rank = 0; pi < numPieces && pieces[pi].span == sidx; ++pi, ++rank ) {
                        const detail::XPiece& piece = pieces[pi];
                        if ( out->numBrushes == out->maxBrushes ) { return failure( CAPACITY, nullptr ); }
                        FoldBrush brush{}; brush.firstSide = out->numSides; brush.tile = tile.tileId; brush.spanId = s.id;
                        brush.generation = s.generation; brush.column = uint16_t( c ); brush.tri = uint8_t( tri ); brush.piece = rank;
                        for ( uint32_t q = 0; q < piece.numSides; ++q ) {
                            const detail::XSide& xside = piece.side[q];
                            FoldSide side{}; side.role = uint8_t( xside.role );
                            if ( xside.role < 2 ) { side.material = s.material[xside.role]; }
                            else if ( xside.role == ROLE_INTERNAL ) { side.flags = FSF_BURIED; side.material = MAT_CAULK; }
                            else {
                                const uint32_t k = uint32_t( xside.role ) - ROLE_SIDE0, j = ( k + 1 ) % 3;
                                uint32_t e = 0; while ( e < 2 && piece.latticeFace[e] != int32_t( k ) ) { ++e; }
                                int64_t pa, qa, pb, qb;
                                detail::MEdgeT( in, k, piece.vertex[e], &pa, &qa ); detail::MEdgeT( in, k, piece.vertex[( e + 1 ) % 3], &pb, &qb );
                                const int64_t bottom[2] = { prism.point[k].z, prism.point[j].z }, ztop[2] = { prism.point[k + 3].z, prism.point[j + 3].z };
                                side.flags = detail::MCoveredPart( t, opposite[k], bottom, ztop, pa, qa, pb, qb ) ? FSF_BURIED : 0;
                                side.material = side.flags ? MAT_CAULK : s.material[2];
                            }
                            if ( out->numSides == out->maxSides ) { return failure( CAPACITY, nullptr ); }
                            Status status = InternPlane( &table, xside.key, &side.plane ); if ( status != OK ) { return failure( status, &s ); }
                            if ( side.plane >= keys ) { return failure( CAPACITY, nullptr ); }
                            side.orient = int8_t( xside.orient ); const uint32_t orientation = xside.orient > 0 ? 1 : 0;
                            const uint32_t old = cache[side.plane].side[orientation];
                            if ( old != UINT32_MAX ) { side.triple = out->sides[old].triple; }
                            else {
                                status = CanonicalTriple( xside.key, xside.orient, &side.triple ); if ( status != OK ) { return failure( status, &s ); }
                                cache[side.plane].side[orientation] = out->numSides;
                            }
                            out->sides[out->numSides++] = side;
                        }
                        brush.numSides = out->numSides - brush.firstSide; out->brushes[out->numBrushes++] = brush;
                    }
                }
                continue;
            }
        }
        for ( uint32_t sidx = 0; sidx < column.count[tri]; ++sidx ) {
            const Span& s = tile.spans[column.first[tri] + sidx]; const detail::MPrism& prism = prisms[sidx];
            const Point* point = prism.point;
            if ( out->numBrushes == out->maxBrushes ) { return failure( CAPACITY, &s ); }
            FoldBrush brush{}; brush.firstSide = out->numSides; brush.tile = tile.tileId; brush.spanId = s.id; brush.generation = s.generation;
            brush.column = uint16_t( c ); brush.tri = uint8_t( tri );
            for ( uint32_t role = 0; role < 5; ++role ) {
                if ( !( prism.present & ( 1u << role ) ) ) { continue; }
                const Plane& key = prism.key[role]; const int orient = prism.orient[role];
                Status status = OK; FoldSide side{}; side.role = uint8_t( role );
                if ( role < 2 ) { side.material = s.material[role]; }
                else {
                    const uint32_t k = role - ROLE_SIDE0, j = ( k + 1 ) % 3;
                    const int64_t bottom[2] = { point[k].z, point[j].z }, top[2] = { point[k + 3].z, point[j + 3].z };
                    side.flags = detail::MCovered( t, opposite[k], bottom, top ) ? FSF_BURIED : 0;
                    side.material = side.flags ? MAT_CAULK : s.material[2];
                }
                if ( out->numSides == out->maxSides ) { return failure( CAPACITY, &s ); }
                status = InternPlane( &table, key, &side.plane ); if ( status != OK ) { return failure( status, &s ); }
                side.orient = int8_t( orient ); const uint32_t orientation = orient > 0 ? 1 : 0;
                const uint32_t old = cache[side.plane].side[orientation];
                if ( old != UINT32_MAX ) { side.triple = out->sides[old].triple; }
                else {
                    status = CanonicalTriple( key, orient, &side.triple ); if ( status != OK ) { return failure( status, &s ); }
                    cache[side.plane].side[orientation] = out->numSides;
                }
                out->sides[out->numSides++] = side;
            }
            brush.numSides = out->numSides - brush.firstSide; out->brushes[out->numBrushes++] = brush;
        }
    } }
    out->numPlanes = table.count; out->numTiles = n; return OK;
}

// CR3-7: the fold's own prism rule (MBuildPrism), so the editor's live count and the fold share one emission rule.
inline uint32_t SpanPlaneKeys( const Tile& t, uint32_t span, Plane out[5] ) {
    if ( !out || span >= t.numSpans || !t.spans || !t.samples || ( t.numCols && !t.cols ) ) { return UINT32_MAX; }
    for ( uint32_t c = 0; c < t.numCols; ++c ) { for ( uint32_t tri = 0; tri < 2; ++tri ) {
        const Column& col = t.cols[c];
        if ( span < col.first[tri] || span >= uint32_t( col.first[tri] ) + col.count[tri] ) { continue; }
        if ( col.flags & COL_HOLE ) { return 0; }
        if ( !detail::TVSpanSafe( t, t.spans[span] ) ) { return UINT32_MAX; }
        detail::MPrism prism{};
        if ( detail::MBuildPrism( t, t.spans[span], &prism ) != OK ) { return UINT32_MAX; }
        uint32_t n = 0;
        for ( uint32_t role = 0; role < 5; ++role ) { if ( prism.present & ( 1u << role ) ) { out[n++] = prism.key[role]; } }
        return n;
    } }
    return 0;
}

// hashSlots must already describe out->planes[0..numPlanes), initially all UINT32_MAX.
// Appending is in caller order. On failure counts and hash entries are rolled back.
inline Status AppendFoldTile( const FoldOut& tile, FoldOut* out, uint32_t* hashSlots, uint32_t cap ) {
    if ( &tile == out || !detail::MOutValid( &tile ) || tile.numPlanes > tile.maxPlanes ||
         tile.numSides > tile.maxSides || tile.numBrushes > tile.maxBrushes || ( tile.numBrushes && !tile.numTiles ) ||
         !detail::MOutValid( out ) || !hashSlots || !cap || ( cap & ( cap - 1 ) ) || out->numSides > out->maxSides ||
         out->numBrushes > out->maxBrushes || out->numPlanes > out->maxPlanes ||
         ( out->numTiles && out->numTiles != tile.numTiles ) ) { return BADINPUT; }
    if ( tile.numSides > out->maxSides - out->numSides || tile.numBrushes > out->maxBrushes - out->numBrushes ) { return CAPACITY; }
    const uint32_t oldPlanes = out->numPlanes, oldSides = out->numSides, oldBrushes = out->numBrushes;
    PlaneTable table{ out->planes, out->numPlanes, out->maxPlanes, hashSlots, cap };
    for ( uint32_t k = 0; k < tile.numSides; ++k ) {
        FoldSide side = tile.sides[k]; Status status = side.plane >= tile.numPlanes ? BADINPUT : InternPlane( &table, tile.planes[side.plane], &side.plane );
        if ( status != OK ) {
            for ( uint32_t j = 0; j < cap; ++j ) { if ( hashSlots[j] >= oldPlanes ) { hashSlots[j] = UINT32_MAX; } }
            out->numSides = oldSides; return status;
        }
        out->sides[out->numSides++] = side;
    }
    for ( uint32_t k = 0; k < tile.numBrushes; ++k ) {
        FoldBrush brush = tile.brushes[k]; brush.firstSide += oldSides; out->brushes[oldBrushes + k] = brush;
    }
    out->numBrushes += tile.numBrushes; out->numPlanes = table.count; out->numTiles = tile.numTiles;
    out->xFaces += tile.xFaces; out->xCrossings += tile.xCrossings; out->xAccepted += tile.xAccepted;
    out->xSkipped += tile.xSkipped; out->xPieces += tile.xPieces; return OK;
}

inline size_t FoldScratchBytes( const Tile* t, uint32_t n ) {
    if ( ( n && !t ) || n > 4096 ) { return SIZE_MAX; }
    uint64_t spans = 0; uint32_t largest = 0; size_t local = 16;
    for ( uint32_t i = 0; i < n; ++i ) {
        spans += t[i].numSpans; if ( t[i].numSpans > largest ) { largest = t[i].numSpans; }
        const size_t s = FoldTileScratchBytes( t[i] ); if ( s == SIZE_MAX ) { return SIZE_MAX; } if ( s > local ) { local = s; }
    }
    const uint32_t hash = detail::MPow2( spans * 10 + 1 ), index = detail::MPow2( uint64_t( n ) * 8 + 8 );
    if ( !hash || !index ) { return SIZE_MAX; }
    const uint64_t bytes = uint64_t( hash + uint64_t( index ) + n ) * sizeof( uint32_t ) +
        uint64_t( largest ) * 5 * sizeof( Plane ) + local + 64;
    return bytes > SIZE_MAX ? SIZE_MAX : size_t( bytes );
}
inline Status Fold( const Tile* t, uint32_t n, const FoldParams& p, void* scratch, size_t bytes, FoldOut* out,
                    Diag* d, uint32_t maxD, uint32_t* numD ) {
    detail::MReset( out ); if ( numD ) { *numD = 0; }
    if ( !numD || ( n && !t ) || n > 4096 || p.xsplit != 0 || ( maxD && !d ) || !detail::MOutValid( out ) || !scratch ) { return BADINPUT; }
    const size_t need = FoldScratchBytes( t, n ); if ( need == SIZE_MAX || bytes < need ) { return CAPACITY; }
    uint64_t spans = 0; uint32_t largest = 0;
    for ( uint32_t i = 0; i < n; ++i ) { spans += t[i].numSpans; if ( t[i].numSpans > largest ) { largest = t[i].numSpans; } }
    const uint32_t hc = detail::MPow2( spans * 10 + 1 ), ic = detail::MPow2( uint64_t( n ) * 8 + 8 );
    detail::MArena arena{ static_cast<unsigned char*>( scratch ), bytes };
    uint32_t* index = arena.Take<uint32_t>( ic ); uint32_t* order = arena.Take<uint32_t>( n );
    uint32_t* hash = arena.Take<uint32_t>( hc ); Plane* planes = arena.Take<Plane>( size_t( largest ) * 5 );
    if ( !index || !order || !hash || !planes ) { return CAPACITY; }
    TileIndex ix{}; Status status = BuildTileIndex( t, n, index, ic, &ix ); if ( status != OK ) { return status; }
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t written = *numD < maxD ? *numD : maxD;
        const uint32_t count = ValidateTile( t, n, ix, i, maxD > written ? d + written : nullptr, maxD - written );
        *numD = count > UINT32_MAX - *numD ? UINT32_MAX : *numD + count;
    }
    if ( *numD ) { return BADINPUT; }
    detail::MSortTiles( t, order, n );
    for ( uint32_t k = 0; k < hc; ++k ) { hash[k] = UINT32_MAX; }
    for ( uint32_t k = 0; k < n; ++k ) {
        const uint32_t oldSides = out->numSides, oldBrushes = out->numBrushes;
        FoldOut local{ planes, 0, largest * 5, out->sides ? out->sides + oldSides : nullptr, 0, out->maxSides - oldSides,
            out->brushes ? out->brushes + oldBrushes : nullptr, 0, out->maxBrushes - oldBrushes, 0, 0, 0, 0, 0, 0 };
        status = FoldTile( t, n, ix, order[k], p, arena.data, arena.bytes, &local, d, maxD, numD );
        if ( status == OK ) { status = AppendFoldTile( local, out, hash, hc ); }
        if ( status != OK ) { detail::MReset( out ); return status; }
    }
    out->numTiles = n; return OK;
}

namespace detail {
struct FText {
    char* data; uint64_t used;
    inline void Char( char ch ) { if ( data ) { data[used] = ch; } ++used; }
    inline void String( const char* text ) { while ( *text ) { Char( *text++ ); } }
    inline void Number( int64_t value ) {
        if ( value < 0 ) { Char( '-' ); }
        uint64_t magnitude = exact::detail::AbsU64( value ); char digits[20]; uint32_t count = 0;
        do { digits[count++] = char( '0' + magnitude % 10 ); magnitude /= 10; } while ( magnitude );
        while ( count ) { Char( digits[--count] ); }
    }
};
inline uint64_t FWrite( const FoldOut& f, const Tile* tiles, char* buf ) {
    FText text{ buf, 0 }; const Tile* materialTile = nullptr;
    for ( uint32_t b = 0; b < f.numBrushes; ++b ) {
        const FoldBrush& brush = f.brushes[b];
        if ( !materialTile || materialTile->tileId != brush.tile ) {
            materialTile = nullptr;
            for ( uint32_t i = 0; i < f.numTiles; ++i ) {
                if ( tiles[i].tileId == brush.tile ) { materialTile = &tiles[i]; break; }
            }
            if ( !materialTile ) { return UINT64_MAX; }
        }
        text.String( "{\n" );
        for ( uint32_t k = 0; k < brush.numSides; ++k ) {
            const FoldSide& side = f.sides[brush.firstSide + k];
            for ( uint32_t v = 0; v < 3; ++v ) {
                if ( v ) { text.Char( ' ' ); } text.String( "( " ); text.Number( side.triple.p[v].x ); text.Char( ' ' );
                text.Number( side.triple.p[v].y ); text.Char( ' ' ); text.Number( side.triple.p[v].z ); text.String( " )" );
            }
            text.Char( ' ' );
            if ( side.flags & FSF_BURIED ) { text.String( "common/caulk" ); }
            else {
                const char* token = materialTile->materials[side.material]; const uint32_t length = MaterialTokenLength( token );
                for ( uint32_t j = 0; j < length; ++j ) { text.Char( token[j] ); }
            }
            const Plane& p = f.planes[side.plane];
            const uint64_t a = exact::detail::AbsU64( p.a ), bb = exact::detail::AbsU64( p.b ), c = exact::detail::AbsU64( p.c );
            text.String( c >= a && c >= bb ? " [ 1 0 0 0 ] [ 0 -1 0 0 ]" :
                         a >= bb ? " [ 0 1 0 0 ] [ 0 0 -1 0 ]" : " [ 1 0 0 0 ] [ 0 0 -1 0 ]" );
            text.String( " 0 1 1\n" );
        }
        text.String( "}\n" );
    }
    return text.used;
}
} // namespace detail
inline uint32_t WriteBrushText( const FoldOut& f, const Tile* t, char* buf, uint32_t cap ) {
    const uint64_t size = detail::FWrite( f, t, nullptr );
    // The uint32 API cannot represent longer text; no partial text is written.
    if ( size > UINT32_MAX ) { return UINT32_MAX; }
    if ( size <= cap && buf ) { detail::FWrite( f, t, buf ); if ( size < cap ) { buf[size] = '\0'; } }
    return uint32_t( size );
}
}} // namespace exact::terrain
#endif // EXACT_PART_T3M_FOLDMAP_H

#endif // EXACT_TERRAIN_H
