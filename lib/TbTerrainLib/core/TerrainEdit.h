#ifndef TERRAIN_EDIT_H
#define TERRAIN_EDIT_H

#include <cstdint>
#include <string>
#include <vector>
#include <exact/ExactTerrain.h>

// M3.1 editor-only edit form. Geometry validity belongs exclusively to the
// frozen exact::terrain::Validate; conversion success is not validation.
// Inputs remain alive during calls; non-null output pointers are required.
// EditSet tiles are non-null, distinct and ascending by unsigned tileId.
// Allocation failure: Pack/Unpack return CAPACITY without changing output;
// ValidateSet's own allocation failure returns UINT32_MAX without changing
// output (a nested Pack failure becomes canonical per D11). APIs without a
// failure channel terminate on allocation failure; no exception escapes.
namespace terrainedit {

struct ESample { uint32_t id, gen; int16_t x, y, z; uint8_t blend, flags; };
struct ESpan   { uint32_t id, gen; uint32_t smp[6]; uint16_t mat[3], flags; int16_t lotag, hitag; };   // smp = sample ids: bot v0 v1 v2, top v0 v1 v2
struct ETile   { uint32_t tileId; int32_t origin[3]; uint16_t step, N; std::vector<std::string> mats;
                 std::vector<uint8_t> diag, colFlags; std::vector<uint32_t> colGen;               // N*N, index j*N+i
                 std::vector<std::vector<ESpan>> tri;                                              // 2*N*N, index (j*N+i)*2+t, bottom-up
                 std::vector<std::vector<ESample>> vert;                                           // (N+1)^2, index j*(N+1)+i, by (z, id)
                 uint32_t nextSpanId, nextSampleId; };                                             // 1 + max id in the tile
struct Packed  { std::vector<exact::terrain::Column> cols; std::vector<exact::terrain::Span> spans; std::vector<exact::terrain::Sample> samples;
                 std::vector<std::string> mats; std::vector<const char*> matPtrs; std::string name; exact::terrain::Tile view;   // name: CR-M31-1
                 Packed() = default; Packed( const Packed& o ); Packed( Packed&& o ) noexcept;
                 Packed& operator=( const Packed& o ); Packed& operator=( Packed&& o ) noexcept; };

// PACKED OWNERSHIP CONTRACT (CR-M31-1 granted): mats holds exactly view.numMaterials materials, matPtrs their c_str()s, and
// name the row name (detail::RowName(tileId)); view points into this Packed's own members (cols, spans, samples, matPtrs,
// name). A short name lives inside the std::string object itself (small-string buffer), so copying or moving a Packed
// re-points view at the destination's own members (the special members call RebindPacked; layout unchanged). After
// editing the members by hand, call RebindPacked.
void RebindPacked( Packed* p );
exact::Status Unpack( const exact::terrain::Tile& in, ETile* out );
exact::Status Pack( const ETile& in, Packed* out );           // I1 order, GC of unreferenced samples, unused materials dropped (order kept)
// Both conversions leave output untouched on failure. Unpack copies bounded
// material tokens, ignores Tile.name and uses frozen I4VertexCoord (which clamps
// to [0,N]); out-of-bounds coordinates are therefore Validate's responsibility.
// Pack preserves triangle order, sorts each vert list by (z,id), and writes
// reserved=0. Empty tiles retain material 0; an empty material table is BADINPUT.
// Packed span/sample totals are at most 65535, as required by frozen Validate.
uint32_t      Stamp( const ETile& before, ETile* after, uint32_t strokeId );   // SC3.3; returns records stamped
// Stamp compares IDs and material names, never packed indices or generations.
// Only samples referenced by after are considered. Unchanged generations are
// restored from before; changed/new samples propagate to spans, not columns.
// A changed column count/diagonal/flags stamps it; first indices never do.
// after has the specified parallel array sizes; before may be an empty ETile.

struct SRef    { uint16_t tile; uint32_t sampleId; };
struct EditSet { std::vector<ETile*> tiles; };                             // tiles ascending tileId (plain map, A1)
struct Classes { std::vector<uint32_t> classOf; std::vector<SRef> members; std::vector<uint32_t> first; };   // CSR over classes
constexpr uint32_t NO_CLASS = 0xFFFFFFFFu;
void BuildClasses( const EditSet& s, Classes* out );                        // SC3.4 coincidence and rank pairing
uint32_t ClassOfSample( const EditSet& s, const Classes& c, uint16_t tile, uint32_t sampleId );
uint32_t NumClasses( const Classes& c );
// Classes sort by map-frame (Y,X,z,rank); rank sorts equal XYZ within each tile
// by sample ID, including unreferenced samples. Members sort by EditSet index.
// classOf[sum(t<tile, nextSampleId[t]) + sampleId] is the class or NO_CLASS.
// Preconditions: IDs are unique, 0 < id < nextSampleId, tile index fits uint16_t,
// and CSR sizes fit uint32_t. The lowest tileId member is the XY authority.
void SheetNeighbours( const EditSet& s, const Classes& c, uint32_t cls, bool bottom, std::vector<uint32_t>* out );   // via cap edges only
// Distinct ascending classes, excluding cls. Each member scans that tile's
// triangles/spans; ID lookup helpers scan vert/tri lists (linear record cost).
// Wedge/pinch samples participate independently in both cap roles.

uint32_t NewSpanId( ETile* t );
uint32_t NewSampleId( ETile* t );
// Allocation is next++. Interval strokes allocate through 2C-2's T7 edits, whose new ids follow T7's (vertex, z) rank per
// call (review M2/m6: the processing-order rule is struck). Counters must not exhaust uint32_t during editing. Unpack gives
// 1+max present (1 if empty; unsigned wrap to 0 denotes exhaustion for max==UINT32_MAX). After GC the maximum stored ID can
// fall, so "ids never reused within a tile in a session" holds only because WP3.5 keeps a per-tile high-water mark outside
// this core (review m6); kernels keep next*Id at the larger of their input's and the edit's.
void TriangleVertices( uint16_t N, uint8_t diagonal, uint32_t column, uint32_t tri, uint32_t v[3] );
bool FindSample( const ETile& t, uint32_t sampleId, uint32_t* vertex, uint32_t* pos );   // linear scan
bool FindSpan( const ETile& t, uint32_t spanId, uint32_t* triIndex, uint32_t* pos );
// Review m2: an id index for the hot paths (valid until the tile's vert lists change).
struct SampleIndex { std::vector<uint32_t> id, vertex, pos; };   // parallel, ascending id
void BuildSampleIndex( const ETile& t, SampleIndex* out );
bool FindSample( const SampleIndex& x, uint32_t sampleId, uint32_t* vertex, uint32_t* pos );   // binary search

enum Outcome : uint8_t { EXACT = 0, APPROXIMATED = 1, REFUSED = 2 };
// TC4 as 2C-2 rev R amends it: I12/I13 (codes 19, 20) and cellplane (13) are dropped (A1, A2); the editor's own codes
// keep their numbers so counters and logs stay comparable.
static_assert( exact::terrain::DIAG_DECODE == 18, "TC4 diagnostic codes end at decode" );
constexpr uint32_t K_ADJACENT = 21, K_PINNED = 22, K_EMPTY = 23, K_APPROX = 24, K_APPROX_OFFERED = 25, K_APPROX_ACCEPTED = 26, K_APPROX_DECLINED = 27, K_CODE_COUNT = 28;
const char* CodeWord( uint32_t code );
struct KDiag { uint32_t code; uint16_t tile; uint32_t column; uint8_t tri; uint32_t spanId, sampleId; int32_t a, b; };   // tile = EditSet index
// (a,b): frozen TC4 diagnostics retain exact::terrain::Diag's payload verbatim:
// vertex/order/pinch/merge/thin: vertex index and span position; caps/range/
// displace/thin(volume): actual and limit; canonical/orient/cellplane/
// nonconforming/edgecontact/fancontact: column and triangle; decode: byte
// offset and key index. Other TC4 payloads are preserved unchanged.
// Clamp/approx: requested and applied map-frame z. Adjacent/pinned/empty and
// approximation answer counters use (0,0) unless a kernel documents a payload.
// FromDiag resolves a named span's column/triangle; otherwise it uses the
// column-bearing codes' payload. Unknown tile/column/triangle use UINT16_MAX,
// UINT32_MAX/UINT8_MAX respectively; IDs and (a,b) are always preserved.
struct KOut { uint8_t outcome; std::vector<KDiag> diags; uint32_t changed; };   // changed = records the kernel changed, 0 when REFUSED
KDiag FromDiag( const EditSet& s, const exact::terrain::Diag& d );
uint32_t ValidateSet( const EditSet& s, std::vector<exact::terrain::Diag>* out );
// The stroke gate's validator (SC3.5 Revision 2). Plain map: every tile packed and validated together in the document frame
// with clip = false. Worldspace document (review m4): the tiles are grouped by cell — a tile belongs to its XY cell and to
// every Z cell whose open slab (8192 cz - 4096, 8192 cz + 4096) its sample heights overlap (TC1: a tile crossing a horizontal
// cell plane is written into every cell its spans intersect) — translated to cell-local origins and validated per group with
// CellFoldParams( 0 ) (I9b and the knife rule included; worldBoundaryFaces unknown to the editor, so conservative); exact
// duplicates across groups are reported once. Then the editor-side I9a: unequal edge-trace lists on a vertical cell-plane
// lattice edge whose two tiles are both in s (an edge with one side absent is the exporter's). I10 (the fold's P1-P7) is
// not checked here: WP3.9a's cell fold raises it as a `nonconforming` issue naming the strokeId. So the gate is "adds no
// TC4 diagnostic Validate can see", not "TC4-valid I1-I13" (review m4). Pack failure contributes canonical for that tile.
void NewDiags( const std::vector<exact::terrain::Diag>& before, const std::vector<exact::terrain::Diag>& after, std::vector<exact::terrain::Diag>* fresh );
// Multiset difference by (code,tileId,spanId,sampleId), retaining after order.
// The stroke gate on what an edit changed (review F6; builder A's note B/a-answer-gate.md): before and after hold the same
// tiles in the same (ascending tileId) order and changed[i] marks the tiles whose image differs. ValidateSet runs on the
// changed tiles and every tile of the set among their eight neighbours (corners included), in set order, before and after
// alike, and the result is NewDiags of the two: equal to NewDiags( ValidateSet( before ), ValidateSet( after ) ) over the
// whole set, as a tile-local rule of an unchanged tile and a pair rule of two unchanged tiles give the same diagnostics
// before and after, a pair rule lands on the later tile of the pair in either order, and the set-wide rules (duplicate id
// or origin, the tile cap) cannot change in an edit. Returns the fresh count, or UINT32_MAX when a ValidateSet fails.
uint32_t FreshDiags( const EditSet& before, const EditSet& after, const std::vector<bool>& changed,
                     std::vector<exact::terrain::Diag>* fresh );

enum StrokeKind : uint8_t { SK_RAISE, SK_LOWER, SK_SMOOTH, SK_ADD, SK_CARVE, SK_PINCH, SK_PAINT, SK_FIT, SK_SNAP, SK_DISPLACE, SK_DETACH, SK_AUTOFIT, SK_COUNT };
const char* StrokeKindWord( uint8_t kind );
bool IsPromptedKind( uint8_t kind );
enum Answer : uint8_t { ANSWER_NONE = 0, ANSWER_ACCEPT, ANSWER_DECLINE };
struct RefusalCounts { uint32_t n[SK_COUNT][K_CODE_COUNT]; };   // value-initialise to zero
void CountOutcome( RefusalCounts* rc, uint8_t kind, const KOut& k, uint8_t answer );
// Session/per-cell counters are saturating, never saved or undone. Refusals use
// first diagnostic (empty list -> K_EMPTY); approximated drags use K_APPROX;
// prompted approximations count offered plus accepted/declined when answered.

constexpr uint32_t FIT_MAX_REGION_CAPS = 1024;
// M3.4: AutoFit calls FitPoints once per BFS step. Its O(n^2) pair pass makes
// growth O(n^3). M2.5: 42 ms/5184 points (~3 ns/pair), estimating ~0.1 s for
// 1024 caps at tau 8; tau 64 costs ~10 ms/call even for a small region, so M3.4
// must also cap calls. A cap with displaced vertices may not seed a region:
// FitPoints refuses a set without on-lattice pairs.
bool CapHasDisplacedVertex( const ETile& t, uint32_t triIndex, uint32_t pos, bool bottom );

// M3.2 declarations only: implemented in StrokeZ.cpp / StrokeInterval.cpp.
enum Falloff : uint8_t { FALLOFF_SMOOTH = 0, FALLOFF_FLAT = 1, FALLOFF_LINEAR = 2 };
struct Dab  { int64_t cx16, cy16; int32_t radius; uint8_t falloff; };      // centre in 1/16 unit, map frame; radius in units, 1..65536
struct Pick { uint16_t tile; uint32_t spanId; uint8_t bottom; };          // a cap: EditSet index, span id, role (1 = bottom cap)
uint32_t DabWeight( const Dab& d, int64_t x16, int64_t y16 );             // Q16 weight, 0 at d >= r
KOut ZApply( EditSet& s, const Classes& c, const std::vector<int64_t>& proposedZ, bool strict );   // proposedZ[class] = map-frame z
KOut RaiseLower( EditSet& s, const Pick& p, const Dab& d, int32_t amount );
KOut Smooth( EditSet& s, const Pick& p, const Dab& d, uint32_t strengthQ16 );
KOut Snap( EditSet& s, int32_t quantum, bool xy, const std::vector<bool>* selectedTiles = nullptr );
// Review m3: selectedTiles (size = s.tiles.size(); null = every tile) chooses the classes to snap: those with a member in a
// selected tile. A snapped class that would also move a member in an unselected (ring) tile -> REFUSED K_ADJACENT; a
// wrong-sized vector -> REFUSED range.
KOut Paint( EditSet& s, const Pick& p, const Dab& d, uint8_t roleMask, const char* material, int16_t blendDelta );   // roleMask bit k = material slot k (top, bottom, sides)
enum GenKind : uint8_t { GEN_FLAT = 0, GEN_NOISE = 1 };
struct GenParams { int16_t tx, ty; int32_t originZ; uint16_t step; uint8_t kind; int32_t base, height, amplitude; double frequency, roughness; int32_t seed; const char* mats[3]; };   // z values map frame; origin = (1024 tx, 1024 ty, originZ); mats = top, bottom, side
KOut Generate( const GenParams& g, ETile* out );
struct StampCol { int32_t I, J, lo, hi; };                                 // map-frame lattice index (X = I*s, Y = J*s) and Z interval; lo >= hi = empty there
// Interval strokes are a thin layer over 2C-2's public T7 edits (SC3.5 Revision 2, review M1/M2): ApplyIntervalsEx,
// PinchVerticesEx and DetachColumnsEx do all record surgery and stamp generation = strokeId on what they write. The trailing
// strokeId is the one T7 stamps (>= 1); K_STROKE_PENDING (the default) marks records for the facade's Stamp( before,
// after, realId ), which overrides every generation by content (SC3.3).
constexpr uint32_t K_STROKE_PENDING = 0xFFFFFFFFu;
KOut Add  ( EditSet& s, const StampCol* cols, uint32_t n, const char* const mats[3], uint32_t strokeId = K_STROKE_PENDING );
KOut Carve( EditSet& s, const StampCol* cols, uint32_t n, uint32_t strokeId = K_STROKE_PENDING );
enum PinchMode : uint8_t { PINCH_LOWER = 0, PINCH_UPPER = 1, PINCH_MID = 2 };
struct PinchPick { uint16_t tile; uint32_t spanId; uint8_t vertexMask; };  // the gap above span spanId in its triangle; bit k = that triangle's vertex k
KOut Pinch( EditSet& s, const PinchPick* picks, uint32_t n, uint8_t mode, uint32_t strokeId = K_STROKE_PENDING );
struct ColRef { uint16_t tile; uint32_t column; };
KOut Detach( EditSet& s, const ColRef* cols, uint32_t n, uint32_t strokeId = K_STROKE_PENDING );
KOut Displace( EditSet& s, int32_t I, int32_t J, int32_t dx, int32_t dy );   // M3.2c, gated by 2C-2b; declared only

} // namespace terrainedit
#endif // TERRAIN_EDIT_H
