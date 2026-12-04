// AasVis.h - Phase 2C 2C-7 K5, the AAS visualizer's shared core (planner A).
//
// Header-only C++17, no engine or Qt includes, no exceptions thrown, no locale use. One analysis for every user: rbdmap's
// overlay writer, the game's aasVis view, the offline tool aasvis and the sinkbroom panel vendor this file byte for byte.
// A producer fills a Data (the plain-data view of one AAS file), calls Normalize, then Analyze; WriteOverlay writes
// "aasvis 2", ReadOverlay reads it back (and "aasvis 1", issue 10 and older, with no cut sources). Everything a producer
// gives is put in one canonical order first, so the same file gives the same bytes whatever the producer's list order
// (the game's reach lists are reversed against the file).
#ifndef AASVIS_H
#define AASVIS_H

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <system_error>
#include <utility>
#include <vector>

#ifndef AASVIS_ASSERT
#include <cassert>
#define AASVIS_ASSERT( x ) assert( x )
#endif
// A test hook: AASVIS_STAGE( "name" ) marks the end of a stage of Normalize / Prepare / Analyze (a profiler defines it
// before the include); nothing by default.
#ifndef AASVIS_STAGE
#define AASVIS_STAGE( name )
#endif
// The most floor vertex entries an overlay may hold: Floor::first is 32 bits (issue 7). A test may set a smaller limit
// before the include to reach the refusal without a file of 8 GB.
#ifndef AASVIS_MAX_FLOOR_VERTS
#define AASVIS_MAX_FLOOR_VERTS 4294967295ull
#endif

// The same floating-point results from every compiler: no contraction into fused multiply-adds (a Linux build with
// -march=native, an engine built with /fp:fast).
#if defined( _MSC_VER ) && !defined( __clang__ )
#pragma float_control( precise, on, push )
#pragma fp_contract( off )
#elif defined( __clang__ )
#pragma float_control( push )
#pragma clang fp contract( off )
#elif defined( __GNUC__ )
#pragma GCC push_options
#pragma GCC optimize( "fp-contract=off" )
#endif

namespace aasvis
{

// issue 11 (Phase 2C H3): "aasvis 2" = "aasvis 1" with the cut sources' sections (prims, cuts, edgecuts) before the end
// line; the lines from the second to the problems are written as issue 10 wrote them. Readers take 1 and 2 (1: no cut
// sources). issue 12 (H3's review round, before any release of version 2): a prims line ends with the primitive's vertex
// centroid (PointCentroid), so an editor can find the primitive by its shape when its numbers moved.
constexpr int FORMAT_VERSION = 2;
constexpr int FORMAT_VERSION_MIN = 1;

// travel flags, area flags, contents and face flags: the values of neo/aas/AASFile.h
constexpr uint32_t AV_TFL_INVALID = 1u << 0, AV_TFL_WALK = 1u << 1, AV_TFL_CROUCH = 1u << 2, AV_TFL_WALKOFFLEDGE = 1u << 3,
                   AV_TFL_BARRIERJUMP = 1u << 4, AV_TFL_JUMP = 1u << 5, AV_TFL_LADDER = 1u << 6, AV_TFL_SWIM = 1u << 7,
                   AV_TFL_WATERJUMP = 1u << 8, AV_TFL_TELEPORT = 1u << 9, AV_TFL_ELEVATOR = 1u << 10, AV_TFL_FLY = 1u << 11,
                   AV_TFL_SPECIAL = 1u << 12, AV_TFL_WATER = 1u << 21, AV_TFL_AIR = 1u << 22;
// stock walking monsters (d3xp/ai/AI.cpp travelFlags): the overlay's "comp"
constexpr uint32_t AV_MASK_WALKER = AV_TFL_WALK | AV_TFL_AIR;
// every reach but fly: the overlay's "compAll"
constexpr uint32_t AV_MASK_ALL = AV_TFL_WALK | AV_TFL_CROUCH | AV_TFL_WALKOFFLEDGE | AV_TFL_BARRIERJUMP | AV_TFL_JUMP | AV_TFL_LADDER | AV_TFL_SWIM |
                              AV_TFL_WATERJUMP | AV_TFL_TELEPORT | AV_TFL_ELEVATOR | AV_TFL_SPECIAL | AV_TFL_WATER | AV_TFL_AIR;
constexpr uint32_t AV_AREA_FLOOR = 1u << 0, AV_AREA_GAP = 1u << 1, AV_AREA_LEDGE = 1u << 2, AV_AREA_LADDER = 1u << 3,
                   AV_AREA_LIQUID = 1u << 4, AV_AREA_CROUCH = 1u << 5, AV_AREA_REACHABLE_WALK = 1u << 6,
                   AV_AREA_REACHABLE_FLY = 1u << 7;
constexpr uint32_t AV_CONTENTS_SOLID = 1u << 0, AV_CONTENTS_WATER = 1u << 1, AV_CONTENTS_CLUSTERPORTAL = 1u << 2,
                   AV_CONTENTS_OBSTACLE = 1u << 3, AV_CONTENTS_TELEPORTER = 1u << 4;
constexpr uint32_t AV_FACE_SOLID = 1u << 0, AV_FACE_LADDER = 1u << 1, AV_FACE_FLOOR = 1u << 2, AV_FACE_LIQUID = 1u << 3,
                   AV_FACE_LIQUIDSURFACE = 1u << 4;
constexpr uint32_t REACH_CAP_DEFAULT = 4096;                     // MAX_REACH_PER_AREA
constexpr uint64_t MAX_FLOOR_VERTS = AASVIS_MAX_FLOOR_VERTS;      // issue 7: Floor::first's range (uint32)
constexpr int64_t AV_MAX_AREA_TRAVEL_TIMES = INT_MAX / 2;          // AASFile.h: INT_MAX / sizeof( unsigned short )
constexpr int64_t AV_MAX_AAS_TREE_DEPTH = 128;                     // AASFile.h: MAX_AAS_TREE_DEPTH (issue 8)
constexpr uint64_t RAM_BUDGET_BYTES = 16000000000ull;           // R5: 16 GB read as 16,000,000,000 B
// R5.5: the om64k hull's AAS increment (private bytes with AAS minus without) over its six types' areas at E = 64
constexpr uint64_t RAM_REF_BYTES = 3428790272ull, RAM_REF_AREAS = 1977911ull;
constexpr double SEAM_TOUCH = 1.0;      // u: floor edges this close (XY) lie on one line
constexpr double SEAM_MIN_LEN = 2.0;    // u: the shortest shared floor boundary that is a seam

enum Level : uint8_t { LEVEL_INFO = 0, LEVEL_WARN = 1, LEVEL_ERROR = 2 };
enum Kind : uint8_t
{
	K_OVERCAP, K_TRAVELTIMES, K_NEARCAP, K_AIRLEAF, K_ISLAND, K_TRAP, K_ENTRYONLY, K_MONSTERISLAND, K_SPAWNOFF,
	K_SEAMGAP, K_HIGHSTEP, K_CLUSTERCACHE, K_PORTALONESIDED,
	K_STARTOFF, K_STARTSAPART,    // issue 7: the player starts' two rows (one INFO, one WARN at most)
	K_SEALEDISLAND, K_ONEWAYWALK, K_TREEDEPTH,    // issue 8: rock tops (INFO), the compiler's one-way walks (INFO), a refusal
	K_COUNT
};
// area classes under a mask, against the main set
enum Class : int8_t { CLS_NONE = -1, CLS_ISLAND = 0, CLS_ENTRYONLY = 1, CLS_TRAP = 2, CLS_MAIN = 3 };
enum SeedKind : uint8_t { SEED_PLAYER = 0, SEED_MONSTER = 1, SEED_OTHER = 2 };

inline const char* KindName( int k )
{
	static const char* const names[K_COUNT] = { "overCap", "travelTimes", "nearCap", "airLeaf", "island", "trap", "entryOnly",
		"monsterIsland", "spawnOff", "seamGap", "highStep", "clusterCache", "portalOneSided", "startOff", "startsApart",
		"sealedIsland", "oneWayWalk", "treeDepth" };
	return ( k >= 0 && k < K_COUNT ) ? names[k] : "?";
}
// what each kind asks the mapper to change, naming the helper that does it (Phase 2C H12; core issue 10: a solid brush
// removes areas only up to the ceiling or sky)
inline const char* KindFix( int k )
{
	static const char* const fixes[K_COUNT] = {
		"refused: break up the open air with editor/visportal curtains (sinkbroom's curtain helper), or turn the air split on",
		"refused: too many travel times; break up the open air with editor/visportal curtains (sinkbroom's curtain helper), or the air split",
		"near the reach cap: editor/visportal curtains (sinkbroom's curtain helper) or the air split, before a refusal",
		"a pure-air area above the split trigger: turn the air split on, or editor/visportal curtains",
		"floor cut off from the main set both ways: a separate section by design, or a missing ramp or step (a common/monster_clip ramp: monsters collide with it too); where no monster goes, an editor/aassolid or func_aas_solid brush up to the ceiling or sky removes it (a lower one leaves a floor on its top)",
		"reached from the main set with no way back (a one-way drop or door): by design, or a missing way out (a step, or a common/monster_clip ramp); filling it with editor/aassolid or func_aas_solid removes it",
		"leads into the main set but cannot be reached from it: by design, or a missing way in (a step, or a common/monster_clip ramp)",
		"monsters that cannot get to the main set (an island or a one-way section): by design, or move them, or join the parts (a step, or a common/monster_clip ramp)",
		"no floor of this type under the monster within the fall height: move it (or it is placed in the air by design); on detail the AAS does not see (func_static, models), put a common/monster_clip floor under it",
		"adjacent floors with no reach either way: weld or snap the seam, or lay a common/monster_clip slab over it (one floor, and monsters collide with it)",
		"a step walking monsters cannot take: lower the step, or add a ramp (common/monster_clip: monsters collide with it too)",
		"a cluster's routing cache is over aas_routingCacheKB: editor/visportal curtains split the cluster; else the AI package's budget",
		"a curtain removed a walk-off reach: move the curtain (editor/visportal) off the ledge",
		"no player start stands on this type's floor (not a type the player's places use?): the main set is the largest component; sealed func_aas_solid walls (up to the ceiling or sky) keep a boss type to its arena",
		"player starts in parts that cannot reach each other both ways: the main set is their union; by design, or a missing way (a step, or a common/monster_clip ramp)",
		"floor no reach of any type enters or leaves (no walk, drop, jump or ladder), nothing placed on it: a rock, pillar or post top; nothing goes there (an editor/aassolid or func_aas_solid brush over it up to the ceiling or sky drops its areas; a lower one leaves a floor on its top)",
		"the compiler made a reach one way only between floors within a step (sloped terrain): nothing to author; a trap or entryOnly row says when it cuts a part off",
		"refused: the area tree is deeper than the game allows (128); a convex brush of very many sides wider than a cell is the known cause: split it" };
	return ( k >= 0 && k < K_COUNT ) ? fixes[k] : "?";
}
inline int KindFromName( const std::string& s )
{
	for( int k = 0; k < K_COUNT; k++ )
	{
		if( s == KindName( k ) )
		{
			return k;
		}
	}
	return -1;
}

// issue 11 (Phase 2C H3, "why is this AAS edge here"): what made a floor edge. The compiler records the source of every
// plane it cuts on (the BSP's splits, the gravity, ledge and air-split cuts) and gives each floor edge the source of the
// area's other face along it. The numbers are fixed (the overlay writes the names). What Cut::prim, Cut::side and Cut's
// plane hold for each kind:
//   kind      prim                         side                          plane
//   unknown   -1                           -1                            0 0 0 0
//   side      the brush                    its side, in the file's order  that side as written (see Cut)
//   bevel     the brush                    -1                            the bevel before the box expansion
//   patch     the patch                    -1                            the piece's side before the box expansion
//   terrain   the func_terrain (Prim)      the made brush's side          that side before the box expansion
//   grid      -1                           -1                            the cut (expanded space)
//   midsplit  the brush whose side's       that side                      that side as written
//             plane the BSP took (no brush
//             to change: the BSP's layout
//             placed the cut there)
//   gravity   the brush whose floor ends   its side (-1: a bevel)        that side as written (the cut stands upright
//             at the cut, or -1                                           at the floor's rim; -1 -1 0 0 0 0 when unknown)
//   ledge     the brush whose side stands  that side (-1: a bevel)        the cut (expanded space)
//             at the drop, else the brush
//             whose floor ends there, or -1
//   air       -1                           -1                            the cut (expanded space)
//   bounds    -1                           -1                            the cut (expanded space)
enum CutKind : uint8_t
{
	CUT_UNKNOWN, CUT_SIDE, CUT_BEVEL, CUT_PATCH, CUT_TERRAIN, CUT_GRID, CUT_MIDSPLIT, CUT_GRAVITY, CUT_LEDGE, CUT_AIR,
	CUT_BOUNDS, CUT_COUNT
};
// Cut::flags. SHARED: the cut's plane also holds a side of another map primitive where the compiler cut on it (sides of
// several brushes lie on it: the plane stays while one of them does). OPEN: the area's face along the edge lies between
// two areas, not on a solid: the cut runs on through open space (a side's plane carried on past the brush, a drop's
// edge); without it the face is a wall the edge stands against.
constexpr uint8_t CUT_FLAG_SHARED = 1u << 0;
constexpr uint8_t CUT_FLAG_OPEN = 1u << 1;
constexpr uint8_t CUT_FLAG_MASK = CUT_FLAG_SHARED | CUT_FLAG_OPEN;
enum PrimType : uint8_t { PRIM_BRUSH, PRIM_PATCH, PRIM_TERRAIN, PRIM_COUNT };
inline const char* CutKindName( int k )
{
	static const char* const names[CUT_COUNT] = { "unknown", "side", "bevel", "patch", "terrain", "grid", "midsplit", "gravity",
		"ledge", "air", "bounds" };
	return ( k >= 0 && k < CUT_COUNT ) ? names[k] : "?";
}
// one plain line a kind: what made the edge, and what moves it (the panel and the tool show the same)
inline const char* CutKindText( int k )
{
	static const char* const texts[CUT_COUNT] = {
		"no source recorded: the compiler could not trace this edge",
		"a side of this brush, moved out by the type's box: edit the brush to move the edge",
		"a bevel the compiler adds to this brush at a sloped edge or corner so the box cannot clip it: the brush's shape sets it",
		"a piece of this patch (patches make AAS pieces only for a type with usePatches): edit the patch",
		"a side of a brush the terrain fold made from this func_terrain: edit the terrain there",
		"the AAS BSP's 512-unit world grid (aas_bspMidSplit 0): no brush made it",
		"the AAS BSP's cut of a large region (the midsplit), placed on the plane of this brush side: no brush to change, the BSP's layout sets it",
		"a cut at the rim of this brush's floor, where it ends above a drop or a slope too steep to walk (gravity subdivision): moving the rim moves the edge",
		"a cut at a ledge, so the floor above a drop stays its own area (ledge subdivision): this brush's side at the drop, or its floor's rim, sets it",
		"the air split of an open air region with too many neighbours (aas_airSplit): no brush made it",
		"the map's outer bounds" };
	return ( k >= 0 && k < CUT_COUNT ) ? texts[k] : "?";
}
inline int CutKindFromName( const std::string& s )
{
	for( int k = 0; k < CUT_COUNT; k++ )
	{
		if( s == CutKindName( k ) )
		{
			return k;
		}
	}
	return -1;
}
inline const char* PrimTypeName( int t )
{
	static const char* const names[PRIM_COUNT] = { "brush", "patch", "terrain" };
	return ( t >= 0 && t < PRIM_COUNT ) ? names[t] : "?";
}
inline int PrimTypeFromName( const std::string& s )
{
	for( int t = 0; t < PRIM_COUNT; t++ )
	{
		if( s == PrimTypeName( t ) )
		{
			return t;
		}
	}
	return -1;
}

// ------------------------------------------------------------------------------------------------------------------
// Input: the plain-data view a producer fills
// ------------------------------------------------------------------------------------------------------------------
struct Vec3
{
	float x = 0, y = 0, z = 0;
};
struct Settings
{
	float boxMin[3] = { -24, -24, 0 }, boxMax[3] = { 24, 24, 82 };
	float step = 18, barrier = 32, fall = 64;     // maxStepHeight, maxBarrierHeight, maxFallHeight
	uint32_t reachCap = REACH_CAP_DEFAULT;          // 256 under aas_fault 8
	uint32_t airTrigger = 1024;                     // aas_airSplitTrigger; 0 = unknown (no airLeaf)
	uint32_t cacheKB = 2731;                        // aas_routingCacheKB; 0 = unknown (no clusterCache)
};
struct AreaIn
{
	uint16_t flags = 0, contents = 0;
	int32_t cluster = 0;
	uint32_t flyOut = 0, flyIn = 0;   // fly reaches NOT in Data::reaches (counted, not listed)
	uint32_t travelFlags = 0;         // 0 = from contents: AV_TFL_WATER with water, else AV_TFL_AIR (the file's rule)
	// Every area with no FACE_FLOOR polygon (air, ladder-only, water without floor): CanonicalMean of the start points
	// of ALL its reaches, fly ones included; hasPos = it has a reach. Prepare's centre: the floor centroid when the floor
	// XY area is above 0, else pos when hasPos, else the mean of its polygons' vertex centres, else 0 (boxes never: they
	// are rbdmap's only).
	Vec3 pos;
	bool hasPos = false;
};
struct Floor
{
	int32_t area = 0;
	uint32_t first = 0, count = 0;    // into Data::floorVerts; a AV_FACE_FLOOR or AV_FACE_LADDER polygon of the area
};
struct Box
{
	int32_t area = 0;
	float mins[3] = { 0, 0, 0 }, maxs[3] = { 0, 0, 0 };
};
struct Reach
{
	int32_t from = 0, to = 0;
	uint32_t type = 0;
	Vec3 start, end;
};
struct Seed
{
	uint8_t kind = SEED_OTHER;
	std::string cls;
	Vec3 pos;
	int32_t area = 0;                 // set by Prepare: the floor under the seed (0 = none)
};
struct ClusterIn
{
	int32_t numAreas = 0, numReachableAreas = 0, numPortals = 0;
};
struct Dropped
{
	int32_t from = 0, to = 0;
	Vec3 start, end;
};
// issue 11: a map primitive a cut source names, in the editor's terms, so the editor can find it and check that it is
// still the one the compiler read. entity / brush: the "// entity N" / "// brush M" numbers sinkbroom writes (entities
// in file order, brushes and patches counted together within their entity, from 0); -1 = not known (an entity the map
// file did not hold: a layer's or a patch file's). Terrain: entity = the func_terrain, brush = -1. sides: the brush's
// sides as written (terrain: the made brush's; patch: 0). mins / maxs: the primitive's bounds in the file's coordinates,
// from its own planes or points, before the entity's origin is taken off and before any rotation or box expansion.
// issue 12: centroid = PointCentroid of the primitive's vertices in the same coordinates (a brush: the corners of its
// sides' polygons; terrain: the made brush's; a patch: its control points; a polygon mesh: its vertices). Side count,
// bounds and centroid together tell every brush of a real map from every other (k4base32, vor x8k: none ambiguous), so
// an editor can find the primitive by its shape when its numbers moved; compare each within 0.25 u.
struct Prim
{
	uint8_t type = PRIM_BRUSH;
	int32_t entity = -1, brush = -1, sides = 0;
	float mins[3] = { 0, 0, 0 }, maxs[3] = { 0, 0, 0 };
	float centroid[3] = { 0, 0, 0 };    // issue 12
};
// issue 12: the mean of the distinct points of xyz (count points, x y z each): a point within CENTROID_WELD of an earlier
// kept point in every axis is the same corner (the earlier stands), so the compiler's polygons, which repeat each corner
// once a side with float noise, and an editor's exact vertex list give the same mean. Summed in double, in the order
// given; a non-finite point is skipped; 0 0 0 when none is kept. Linear time (a grid of cells twice the weld).
constexpr float CENTROID_WELD = 0.1f;
inline void PointCentroid( const float* xyz, size_t count, float out[3] )
{
	std::unordered_map<uint64_t, uint32_t> cellFirst;    // a cell's first kept point; the rest chained through next
	std::vector<uint32_t> next( count, UINT32_MAX );
	const auto cellOf = []( float v ) { return static_cast<int64_t>( std::floor( v / ( 2.0f * CENTROID_WELD ) ) ); };
	const auto key = []( int64_t x, int64_t y, int64_t z ) {
		return ( static_cast<uint64_t>( x & 0x1FFFFF ) << 42 ) | ( static_cast<uint64_t>( y & 0x1FFFFF ) << 21 ) | static_cast<uint64_t>( z & 0x1FFFFF );
	};
	double sum[3] = { 0, 0, 0 };
	size_t kept = 0;
	for( size_t i = 0; i < count && i < UINT32_MAX; i++ )
	{
		const float* p = xyz + 3 * i;
		if( !std::isfinite( p[0] ) || !std::isfinite( p[1] ) || !std::isfinite( p[2] ) || std::fabs( p[0] ) > 1e9f || std::fabs( p[1] ) > 1e9f ||
		    std::fabs( p[2] ) > 1e9f )
		{
			continue;
		}
		const int64_t cx = cellOf( p[0] ), cy = cellOf( p[1] ), cz = cellOf( p[2] );
		bool same = false;
		for( int64_t dx = -1; dx <= 1 && !same; dx++ )
		{
			for( int64_t dy = -1; dy <= 1 && !same; dy++ )
			{
				for( int64_t dz = -1; dz <= 1 && !same; dz++ )
				{
					const auto it = cellFirst.find( key( cx + dx, cy + dy, cz + dz ) );
					for( uint32_t j = ( it == cellFirst.end() ) ? UINT32_MAX : it->second; j != UINT32_MAX && !same; j = next[j] )
					{
						const float* q = xyz + 3 * static_cast<size_t>( j );
						same = std::fabs( p[0] - q[0] ) <= CENTROID_WELD && std::fabs( p[1] - q[1] ) <= CENTROID_WELD &&
						       std::fabs( p[2] - q[2] ) <= CENTROID_WELD;
					}
				}
			}
		}
		if( same )
		{
			continue;
		}
		auto ins = cellFirst.emplace( key( cx, cy, cz ), static_cast<uint32_t>( i ) );
		if( !ins.second )
		{
			next[i] = ins.first->second;
			ins.first->second = static_cast<uint32_t>( i );
		}
		kept++;
		for( int k = 0; k < 3; k++ )
		{
			sum[k] += static_cast<double>( p[k] );
		}
	}
	for( int k = 0; k < 3; k++ )
	{
		out[k] = kept ? static_cast<float>( sum[k] / static_cast<double>( kept ) ) : 0.0f;
	}
}
// issue 11: one cut source (see CutKind for what prim, side and the plane hold a kind). The plane: normal (unit) and
// dist with normal . p = dist on it; a side's plane in the file's coordinates as written, its normal out of the brush.
struct Cut
{
	uint8_t kind = CUT_UNKNOWN, flags = 0;
	int32_t prim = -1, side = -1;    // prim: into Data::prims
	float normal[3] = { 0, 0, 0 }, dist = 0;
};
struct Data
{
	int32_t version = FORMAT_VERSION;    // issue 11: the overlay's version when read (ReadOverlay); producers leave it
	std::string map, type;
	uint32_t crc = 0;
	bool refused = false;
	// the byte size of the .aas file this overlay was written beside (rbdmap: the file after Write; the tool: the file
	// it read); -1 = unknown (not written: an overlay before issue 5, a refused type). The editor and the game compare it
	// with the .aas file on disk to prove the overlay belongs to it.
	int64_t aasBytes = -1;
	// issue 8: the area tree's depth when the producer knows it (rbdmap: after Optimize; 0 = not known), and an area at
	// that depth (0 = none). Over AV_MAX_AAS_TREE_DEPTH it gives the treeDepth row (rbdmap refuses such a type); the
	// summary's "treeDepth" carries it
	int32_t treeDepth = 0, treeDepthArea = 0;
	Settings settings;
	std::vector<Vec3> vertices;
	std::vector<uint32_t> floorVerts;
	std::vector<AreaIn> areas;            // index = area number; [0] the dummy
	std::vector<Floor> floors;
	std::vector<Box> boxes;               // rbdmap: non-floor areas, taken before Optimize (display only)
	std::vector<Reach> reaches;           // every non-fly reach (fly ones may be listed too: they count as fly)
	std::vector<std::pair<int32_t, int32_t>> adjacency;   // face-adjacent area pairs
	std::vector<int32_t> split;           // per area, SplitGroups; empty = no node data
	std::vector<Seed> seeds;
	std::vector<ClusterIn> clusters;      // index = cluster number; [0] the dummy; empty = unknown
	std::vector<Dropped> dropped;         // rbdmap: walk-off reaches a cluster portal removed (Normalize sorts them)
	// issue 11, the cut sources (rbdmap only; the game and the tool have none): floorCuts is empty, or parallel to
	// floorVerts: the source of floor f's edge k (vertex k to k + 1, the last back to the first) is
	// cuts[floorCuts[floors[f].first + k]]. Normalize keeps only the cuts the edges use and the prims those name, gives
	// each floor its own run (as floorVerts), sorts both tables and merges equal records.
	std::vector<Prim> prims;
	std::vector<Cut> cuts;
	std::vector<uint32_t> floorCuts;
};

// ------------------------------------------------------------------------------------------------------------------
// Results
// ------------------------------------------------------------------------------------------------------------------
struct AreaOut
{
	uint32_t out = 0, in = 0, fly = 0;    // out and in count every reach, fly included (the game's cap counts them all)
	int32_t comp = -1, compAll = -1;      // strongly connected component under the mask / AV_MASK_ALL; -1 = not a graph node
	int8_t cls = CLS_NONE, clsAll = CLS_NONE;
	uint16_t layer = 0;                   // other floor areas under this one's floor centroid, more than a step below
	int32_t split = 0;
	double floor = 0;                     // XY area of the floor polygons, u^2
	Vec3 c;                               // floor centroid; else AreaIn::pos; else the polygons' mean
	float zmin = 0, zmax = 0;             // floor z range
};
struct Problem
{
	uint8_t kind = 0, level = 0;
	double score = 0;
	int32_t area = 0;
	Vec3 pos;
	int64_t count = 0;    // areas of a component, or candidates merged into this one (monsterIsland: its monsters;
	                      // startOff: the player starts; startsApart: the components holding a start)
	double floor = 0;     // floor u^2 of a component
	int64_t other = -1;   // the other area (seam, step, trap entry, entryOnly exit, portal, startsApart: a start in the
	                      // largest part) or the cluster
	double value = 0;     // out-degree, dz, KB, a class (startsApart: the starts on this type's floor)
};
struct Summary
{
	int64_t areas = 0, floorAreas = 0, reaches = 0, walk = 0, fly = 0, maxOut = 0, maxOutArea = 0, maxIn = 0, maxInArea = 0,
	        travelTimes = 0, comps = 0, weakComps = 0, weakCompsAll = 0, mainAreas = 0, mainFloor = 0, compsAll = 0, mainAreasAll = 0,
	        islands = 0, traps = 0, entryOnly = 0, smallIslands = 0, monsterIslands = 0, spawnsOff = 0, seamGaps = 0,
	        highSteps = 0, nearCap = 0, airLeaves = 0, overCap = 0, clusters = 0, portals = 0, splitGroups = 0,
	        splitAreas = 0, problems = 0, errors = 0, warnings = 0, infos = 0, dropped = 0, ramBytes = 0,
	        sealedIslands = 0, oneWayWalks = 0, treeDepth = 0;
	// issue 8: problems = the rows listed (at most Options::maxProblems), dropped = the rows the cap left out; errors,
	// warnings, infos and every kind's count are the map's, counted before the cut (problems + dropped = errors +
	// warnings + infos; an overlay before issue 8 counted the levels after it)
};
using SummaryField = int64_t Summary::*;
struct SummaryKey
{
	const char* name;
	SummaryField field;
};
inline const SummaryKey* SummaryKeys( size_t& n )
{
	static const SummaryKey keys[] = { { "areas", &Summary::areas }, { "floorAreas", &Summary::floorAreas },
		{ "reaches", &Summary::reaches }, { "walk", &Summary::walk }, { "fly", &Summary::fly }, { "maxOut", &Summary::maxOut },
		{ "maxOutArea", &Summary::maxOutArea }, { "maxIn", &Summary::maxIn }, { "maxInArea", &Summary::maxInArea },
		{ "travelTimes", &Summary::travelTimes }, { "comps", &Summary::comps }, { "weakComps", &Summary::weakComps },
		{ "weakCompsAll", &Summary::weakCompsAll },
		{ "mainAreas", &Summary::mainAreas }, { "mainFloor", &Summary::mainFloor }, { "compsAll", &Summary::compsAll },
		{ "mainAreasAll", &Summary::mainAreasAll }, { "islands", &Summary::islands }, { "traps", &Summary::traps },
		{ "entryOnly", &Summary::entryOnly }, { "smallIslands", &Summary::smallIslands },
		{ "monsterIslands", &Summary::monsterIslands }, { "spawnsOff", &Summary::spawnsOff },
		{ "seamGaps", &Summary::seamGaps }, { "highSteps", &Summary::highSteps }, { "nearCap", &Summary::nearCap },
		{ "airLeaves", &Summary::airLeaves }, { "overCap", &Summary::overCap }, { "clusters", &Summary::clusters },
		{ "portals", &Summary::portals }, { "splitGroups", &Summary::splitGroups }, { "splitAreas", &Summary::splitAreas },
		{ "problems", &Summary::problems }, { "errors", &Summary::errors }, { "warnings", &Summary::warnings },
		{ "infos", &Summary::infos }, { "dropped", &Summary::dropped }, { "ramBytes", &Summary::ramBytes },
		{ "sealedIslands", &Summary::sealedIslands }, { "oneWayWalks", &Summary::oneWayWalks }, { "treeDepth", &Summary::treeDepth } };
	n = sizeof( keys ) / sizeof( keys[0] );
	return keys;
}
// issue 8: the keys an overlay before issue 8 holds; the reader takes the line ending after them (the later keys read 0)
constexpr size_t SUMMARY_KEYS_ISSUE7 = 38;
struct Result
{
	std::vector<AreaOut> areas;
	std::vector<Problem> problems;
	Summary summary;
	std::vector<int32_t> mainComps, mainCompsAll;
	uint32_t mask = AV_MASK_WALKER;
};
struct Options
{
	uint32_t mask = AV_MASK_WALKER;           // the travel flags "reachable" means: a monster def's travelFlags
	uint32_t islandMinFloorAreas = 8;      // the user's ruling: 8 floor areas or 4,096 u^2, smaller = INFO
	double islandMinFloorU2 = 4096;
	uint32_t maxProblems = 4096;           // issue 8: shared out by kind inside the level order (detail::CapProblems)
	double mergeRadius = 256;             // seamGap / highStep candidates of one component pair merge within this
	// the overlay's second mask ("compAll", every non-fly reach). 0 skips it: compAll / clsAll stay -1, compsAll,
	// mainAreasAll and weakCompsAll 0, the problems' "every reach" value -1 (a game's enable can save about a fifth of
	// Analyze); an overlay writer keeps the default
	uint32_t secondMask = AV_MASK_ALL;
};

// ------------------------------------------------------------------------------------------------------------------
// Small helpers
// ------------------------------------------------------------------------------------------------------------------
namespace detail
{
inline float Canon( float v )
{
	return v == 0.0f ? 0.0f : v;    // -0 -> +0
}
inline bool Less( const Vec3& a, const Vec3& b )
{
	if( a.x != b.x )
	{
		return a.x < b.x;
	}
	if( a.y != b.y )
	{
		return a.y < b.y;
	}
	return a.z < b.z;
}
inline bool Same( const Vec3& a, const Vec3& b )
{
	return a.x == b.x && a.y == b.y && a.z == b.z;
}
inline uint32_t FloatBits( float f )
{
	uint32_t u = 0;
	static_assert( sizeof( u ) == sizeof( f ), "float size" );
	const unsigned char* p = reinterpret_cast<const unsigned char*>( &f );
	unsigned char* q = reinterpret_cast<unsigned char*>( &u );
	for( size_t i = 0; i < sizeof( f ); i++ )
	{
		q[i] = p[i];
	}
	return u;
}
inline bool Err( std::string* err, const std::string& why )
{
	if( err )
	{
		*err = why;
	}
	return false;
}
} // namespace detail

// The engine's text float: Token.cpp's ordered binary64 accumulation, then a binary32 cast; the sign applied after
// (aasfloors' EngineFloat). Returns false on a malformed number.
inline bool ParseEngineFloat( const char* s, size_t n, float& out )
{
	size_t p = 0;
	bool negative = false;
	if( p < n && ( s[p] == '-' || s[p] == '+' ) )
	{
		negative = s[p++] == '-';
	}
	double value = 0.0;
	bool any = false;
	while( p < n && s[p] >= '0' && s[p] <= '9' )
	{
		any = true;
		value = value * 10.0 + static_cast<double>( s[p++] - '0' );
	}
	if( p < n && s[p] == '.' )
	{
		++p;
		for( double m = 0.1; p < n && s[p] >= '0' && s[p] <= '9'; m *= 0.1 )
		{
			any = true;
			value = value + static_cast<double>( s[p++] - '0' ) * m;
		}
	}
	if( p < n && s[p] == 'e' )
	{
		++p;
		bool divide = false;
		if( p < n && ( s[p] == '-' || s[p] == '+' ) )
		{
			divide = s[p++] == '-';
		}
		if( !( p < n && s[p] >= '0' && s[p] <= '9' ) )
		{
			return false;
		}
		int exponent = 0;
		while( p < n && s[p] >= '0' && s[p] <= '9' )
		{
			exponent = exponent * 10 + ( s[p++] - '0' );
			if( exponent > 308 )
			{
				return false;
			}
		}
		double m = 1.0;
		for( int i = 0; i < exponent; ++i )
		{
			m *= 10.0;
		}
		value = divide ? value / m : value * m;
	}
	if( !any || p != n )
	{
		return false;
	}
	const float f = static_cast<float>( value );
	if( !std::isfinite( f ) )
	{
		return false;
	}
	out = negative ? -f : f;
	return true;
}
// What a float becomes after the .aas text writer ("%f" = "%1.10f", trailing zeros and '.' stripped,
// File.cpp FS_WriteFloatString) and the game's reader. rbdmap passes its in-memory values through this, so its
// overlay holds the numbers the tool and the game read from the written file.
inline float AasFileFloatSlow( float v )
{
	char buf[400];
	const std::to_chars_result r = std::to_chars( buf, buf + sizeof( buf ), static_cast<double>( v ), std::chars_format::fixed, 10 );
	if( r.ec != std::errc() )
	{
		return v;
	}
	size_t n = static_cast<size_t>( r.ptr - buf );
	while( n > 0 && buf[n - 1] == '0' )
	{
		n--;
	}
	if( n > 0 && buf[n - 1] == '.' )
	{
		n--;
	}
	float f = v;
	return ParseEngineFloat( buf, n, f ) ? f : v;
}
inline float AasFileFloat( float v )
{
	// At |v| >= 1/128 ten decimals are within 5e-11 of v, far inside a float's half step there (2^-31 = 4.7e-10), and the
	// engine's parse adds only ~1e-16 relative: the value comes back unchanged (checked on 4,000,000 floats). Below it
	// the text and the parse decide.
	if( std::fabs( v ) >= 0.0078125f )
	{
		return v;
	}
	return AasFileFloatSlow( v );
}
// A position every producer computes the same way: sorted, summed in double, -0 made +0.
inline Vec3 CanonicalMean( std::vector<Vec3>& points )
{
	Vec3 m;
	if( points.empty() )
	{
		return m;
	}
	for( Vec3& p : points )
	{
		p.x = detail::Canon( p.x );
		p.y = detail::Canon( p.y );
		p.z = detail::Canon( p.z );
	}
	std::sort( points.begin(), points.end(), detail::Less );
	double s[3] = { 0, 0, 0 };
	for( const Vec3& p : points )
	{
		s[0] += static_cast<double>( p.x );
		s[1] += static_cast<double>( p.y );
		s[2] += static_cast<double>( p.z );
	}
	const double n = static_cast<double>( points.size() );
	m.x = detail::Canon( static_cast<float>( s[0] / n ) );
	m.y = detail::Canon( static_cast<float>( s[1] / n ) );
	m.z = detail::Canon( static_cast<float>( s[2] / n ) );
	return m;
}
// "info_player_*" = a player start (the main set's seed); producers choose SEED_MONSTER for a class that uses this AAS
// type (rbdmap: CheckForEntities' ValidEntity), SEED_OTHER otherwise.
inline uint8_t SeedKindOf( const std::string& classname )
{
	return classname.compare( 0, 12, "info_player_" ) == 0 ? SEED_PLAYER : SEED_OTHER;
}
// A face's polygon from its edges chained by their shared vertices. Producers use this, not the edge signs: the AAS
// Optimize step keeps the sign of an edge's FIRST use for every later face that uses it (AASFile_optimize.cpp, the
// edgeRemap / newEdgeIndex loop, stock), so after Optimize a face that shares an edge with an earlier face can carry a
// sign that points the wrong way, and "the start vertex of each signed edge" repeats one corner and loses another.
// edge( k, v0, v1 ) sets the k-th edge's two vertex numbers. The loop starts at edge 0's first vertex; Normalize turns
// it to the canonical rotation and direction. Returns false (out empty) when the edges do not close one loop.
template <class EdgeFn>
bool ChainFace( uint32_t count, EdgeFn edge, std::vector<uint32_t>& out, std::vector<uint32_t>* loopSizes = nullptr )
{
	// A face can also be two loops that touch at a vertex (a figure 8: 47 of the om64k hull's 281,926 floor faces): with
	// loopSizes the loops come one after another in out and their sizes in loopSizes; without it such a face returns
	// false, as a single loop is all the caller takes.
	out.clear();
	if( loopSizes )
	{
		loopSizes->clear();
	}
	if( count < 3 )
	{
		return false;
	}
	std::vector<uint32_t> e0( count ), e1( count );
	std::vector<uint8_t> used( count, 0 );
	for( uint32_t k = 0; k < count; k++ )
	{
		edge( k, e0[k], e1[k] );
	}
	// a dangling edge (one end used by no other edge: a compiler sliver, 9 of the om64k hull's faces) is set aside,
	// repeatedly, before the loops are walked; a face whose vertices all have two edges loses nothing
	uint32_t done = 0, loops = 0;
	for( uint32_t k = 0; k < count; k++ )
	{
		if( e0[k] == e1[k] )
		{
			used[k] = 1;    // a zero-length edge closes nothing
			done++;
		}
	}
	// issue 7: an edge listed twice (a doubled spur, or one boundary edge repeated) cancels in pairs: it adds nothing to
	// the boundary, and walking it closes a loop of two (issue 6 then refused the whole face)
	for( uint32_t k = 0; k < count; k++ )
	{
		for( uint32_t j = k + 1; j < count && !used[k]; j++ )
		{
			if( !used[j] && ( ( e0[j] == e0[k] && e1[j] == e1[k] ) || ( e0[j] == e1[k] && e1[j] == e0[k] ) ) )
			{
				used[k] = 1;
				used[j] = 1;
				done += 2;
			}
		}
	}
	for( bool pruned = true; pruned; )
	{
		pruned = false;
		for( uint32_t k = 0; k < count; k++ )
		{
			if( used[k] )
			{
				continue;
			}
			uint32_t deg0 = 0, deg1 = 0;
			for( uint32_t j = 0; j < count; j++ )
			{
				if( !used[j] )
				{
					deg0 += ( e0[j] == e0[k] ? 1u : 0u ) + ( e1[j] == e0[k] ? 1u : 0u );
					deg1 += ( e0[j] == e1[k] ? 1u : 0u ) + ( e1[j] == e1[k] ? 1u : 0u );
				}
			}
			if( deg0 < 2 || deg1 < 2 )
			{
				used[k] = 1;
				done++;
				pruned = true;
			}
		}
	}
	if( done == count )
	{
		return false;
	}
	while( done < count )
	{
		uint32_t k0 = 0;
		while( used[k0] )
		{
			k0++;
		}
		const uint32_t start = e0[k0];
		uint32_t cur = e1[k0];
		used[k0] = 1;
		done++;
		// the walk's path; when it comes back to a vertex already on it (not the start), the part from there is a loop of
		// its own (a figure 8 whose edges are interleaved), and the walk goes on from that vertex
		std::vector<uint32_t> path( 1, start );
		while( cur != start )
		{
			size_t j = 1;
			while( j < path.size() && path[j] != cur )
			{
				j++;
			}
			if( j < path.size() )
			{
				if( path.size() - j < 3 )
				{
					out.clear();
					if( loopSizes )
					{
						loopSizes->clear();
					}
					return false;
				}
				out.insert( out.end(), path.begin() + static_cast<std::ptrdiff_t>( j ), path.end() );
				if( loopSizes )
				{
					loopSizes->push_back( static_cast<uint32_t>( path.size() - j ) );
				}
				loops++;
				path.resize( j + 1 );
			}
			uint32_t next = count;
			for( uint32_t k = 0; k < count; k++ )
			{
				if( !used[k] && ( e0[k] == cur || e1[k] == cur ) )
				{
					next = k;
					break;
				}
			}
			if( next == count )
			{
				out.clear();
				if( loopSizes )
				{
					loopSizes->clear();
				}
				return false;
			}
			used[next] = 1;
			done++;
			if( path.back() != cur )
			{
				path.push_back( cur );
			}
			cur = e0[next] == cur ? e1[next] : e0[next];
		}
		if( path.size() < 3 )
		{
			out.clear();
			if( loopSizes )
			{
				loopSizes->clear();
			}
			return false;
		}
		out.insert( out.end(), path.begin(), path.end() );
		if( loopSizes )
		{
			loopSizes->push_back( static_cast<uint32_t>( path.size() ) );
		}
		loops++;
	}
	if( loops > 1 && !loopSizes )
	{
		out.clear();
		return false;
	}
	return true;
}
// F7's split groups: a node with two or more parents in the stored tree roots an air split; its leaf areas get the
// root's ordinal (1.., by node number); 0 = none. child( node, k ) returns aasNode_t::children[k] (> 0 node, < 0 area).
template <class ChildFn>
std::vector<int32_t> SplitGroups( size_t numNodes, size_t numAreas, ChildFn child )
{
	std::vector<int32_t> split( numAreas, 0 );
	std::vector<uint8_t> parents( numNodes, 0 );
	for( size_t i = 1; i < numNodes; i++ )
	{
		for( int k = 0; k < 2; k++ )
		{
			const int c = child( i, k );
			if( c > 0 && static_cast<size_t>( c ) < numNodes && parents[static_cast<size_t>( c )] < 2 )
			{
				parents[static_cast<size_t>( c )]++;
			}
		}
	}
	std::vector<uint32_t> seen( numNodes, 0 ), stack;
	int32_t group = 0;
	for( size_t root = 1; root < numNodes; root++ )
	{
		if( parents[root] < 2 )
		{
			continue;
		}
		group++;
		stack.assign( 1, static_cast<uint32_t>( root ) );
		while( !stack.empty() )
		{
			const uint32_t node = stack.back();
			stack.pop_back();
			if( seen[node] == static_cast<uint32_t>( group ) )
			{
				continue;
			}
			seen[node] = static_cast<uint32_t>( group );
			for( int k = 0; k < 2; k++ )
			{
				const int c = child( node, k );
				if( c > 0 && static_cast<size_t>( c ) < numNodes )
				{
					stack.push_back( static_cast<uint32_t>( c ) );
				}
				else if( c < 0 && static_cast<size_t>( -static_cast<int64_t>( c ) ) < numAreas )
				{
					int32_t& s = split[static_cast<size_t>( -static_cast<int64_t>( c ) )];
					if( s == 0 )
					{
						s = group;
					}
				}
			}
		}
	}
	return split;
}

namespace detail
{
// issue 11: the cut sources in one order. Only the cuts the floor edges use are kept, and only the prims those name;
// prims are sorted by (type, entity, brush, sides, mins, maxs, centroid) and cuts by (kind, flags, prim, side, normal, dist), the
// numbers canonical (-0 made +0); equal records merge and the indexes follow. No edge sources: both tables empty.
// Normalize calls it once floorCuts runs along the canonical floors (indexes checked there).
inline void NormalizeCuts( Data& d )
{
	if( d.floorCuts.empty() )
	{
		d.prims.clear();
		d.cuts.clear();
		return;
	}
	for( Prim& pm : d.prims )
	{
		for( int k = 0; k < 3; k++ )
		{
			pm.mins[k] = Canon( pm.mins[k] );
			pm.maxs[k] = Canon( pm.maxs[k] );
			pm.centroid[k] = Canon( pm.centroid[k] );    // issue 12
		}
	}
	for( Cut& cu : d.cuts )
	{
		for( int k = 0; k < 3; k++ )
		{
			cu.normal[k] = Canon( cu.normal[k] );
		}
		cu.dist = Canon( cu.dist );
	}
	std::vector<uint8_t> cutUsed( d.cuts.size(), 0 ), primUsed( d.prims.size(), 0 );
	for( uint32_t ci : d.floorCuts )
	{
		cutUsed[ci] = 1;
	}
	for( size_t i = 0; i < d.cuts.size(); i++ )
	{
		if( cutUsed[i] && d.cuts[i].prim >= 0 )
		{
			primUsed[static_cast<size_t>( d.cuts[i].prim )] = 1;
		}
	}
	auto primLess = []( const Prim& a, const Prim& b ) {
		if( a.type != b.type )
		{
			return a.type < b.type;
		}
		if( a.entity != b.entity )
		{
			return a.entity < b.entity;
		}
		if( a.brush != b.brush )
		{
			return a.brush < b.brush;
		}
		if( a.sides != b.sides )
		{
			return a.sides < b.sides;
		}
		for( int k = 0; k < 3; k++ )
		{
			if( a.mins[k] != b.mins[k] )
			{
				return a.mins[k] < b.mins[k];
			}
		}
		for( int k = 0; k < 3; k++ )
		{
			if( a.maxs[k] != b.maxs[k] )
			{
				return a.maxs[k] < b.maxs[k];
			}
		}
		for( int k = 0; k < 3; k++ )    // issue 12
		{
			if( a.centroid[k] != b.centroid[k] )
			{
				return a.centroid[k] < b.centroid[k];
			}
		}
		return false;
	};
	auto cutLess = []( const Cut& a, const Cut& b ) {
		if( a.kind != b.kind )
		{
			return a.kind < b.kind;
		}
		if( a.flags != b.flags )
		{
			return a.flags < b.flags;
		}
		if( a.prim != b.prim )
		{
			return a.prim < b.prim;
		}
		if( a.side != b.side )
		{
			return a.side < b.side;
		}
		for( int k = 0; k < 3; k++ )
		{
			if( a.normal[k] != b.normal[k] )
			{
				return a.normal[k] < b.normal[k];
			}
		}
		return a.dist < b.dist;
	};
	std::vector<uint32_t> order;
	for( size_t i = 0; i < d.prims.size(); i++ )
	{
		if( primUsed[i] )
		{
			order.push_back( static_cast<uint32_t>( i ) );
		}
	}
	std::sort( order.begin(), order.end(), [&]( uint32_t x, uint32_t y ) {
		return primLess( d.prims[x], d.prims[y] ) || ( !primLess( d.prims[y], d.prims[x] ) && x < y );
	} );
	std::vector<int32_t> primNew( d.prims.size(), -1 );
	std::vector<Prim> prims;
	for( uint32_t i : order )
	{
		if( prims.empty() || primLess( prims.back(), d.prims[i] ) )
		{
			prims.push_back( d.prims[i] );
		}
		primNew[i] = static_cast<int32_t>( prims.size() - 1 );
	}
	order.clear();
	for( size_t i = 0; i < d.cuts.size(); i++ )
	{
		if( cutUsed[i] )
		{
			Cut& cu = d.cuts[i];
			cu.prim = cu.prim >= 0 ? primNew[static_cast<size_t>( cu.prim )] : -1;
			order.push_back( static_cast<uint32_t>( i ) );
		}
	}
	std::sort( order.begin(), order.end(), [&]( uint32_t x, uint32_t y ) {
		return cutLess( d.cuts[x], d.cuts[y] ) || ( !cutLess( d.cuts[y], d.cuts[x] ) && x < y );
	} );
	std::vector<uint32_t> cutNew( d.cuts.size(), 0 );
	std::vector<Cut> cuts;
	for( uint32_t i : order )
	{
		if( cuts.empty() || cutLess( cuts.back(), d.cuts[i] ) )
		{
			cuts.push_back( d.cuts[i] );
		}
		cutNew[i] = static_cast<uint32_t>( cuts.size() - 1 );
	}
	for( uint32_t& ci : d.floorCuts )
	{
		ci = cutNew[ci];
	}
	d.prims.swap( prims );
	d.cuts.swap( cuts );
}
} // namespace detail

// ------------------------------------------------------------------------------------------------------------------
// Normalize: one canonical order for everything a producer gives
// ------------------------------------------------------------------------------------------------------------------
inline bool Normalize( Data& d, std::string* err = nullptr )
{
	using detail::Canon;
	// every index is checked here, before anything is read through it (Prepare checks them again)
	const int64_t numAreas = static_cast<int64_t>( d.areas.size() );
	uint64_t floorVertTotal = 0;    // issue 7: the polygons' vertex entries after Normalize (ranges may be shared)
	for( const Floor& f : d.floors )
	{
		if( f.first > d.floorVerts.size() || f.count > d.floorVerts.size() - f.first )
		{
			return detail::Err( err, "floor polygon range out of floorVerts" );
		}
		if( f.area <= 0 || f.area >= numAreas )
		{
			return detail::Err( err, "floor area out of range: " + std::to_string( f.area ) );
		}
		floorVertTotal += f.count;
	}
	if( floorVertTotal > MAX_FLOOR_VERTS )
	{
		return detail::Err( err, "floor vertices pass 2^32: " + std::to_string( floorVertTotal ) );
	}
	for( uint32_t vi : d.floorVerts )
	{
		if( vi >= d.vertices.size() )
		{
			return detail::Err( err, "floor vertex out of range: " + std::to_string( vi ) );
		}
	}
	for( const Reach& re : d.reaches )
	{
		if( re.from <= 0 || re.from >= numAreas || re.to <= 0 || re.to >= numAreas )
		{
			return detail::Err( err, "reach area out of range: " + std::to_string( re.from ) + " -> " + std::to_string( re.to ) );
		}
	}
	for( const Box& bx : d.boxes )
	{
		if( bx.area <= 0 || bx.area >= numAreas )
		{
			return detail::Err( err, "box area out of range: " + std::to_string( bx.area ) );
		}
	}
	// issue 11: the cut sources' indexes and numbers (a non-finite one would reach the sorts)
	if( !d.floorCuts.empty() && d.floorCuts.size() != d.floorVerts.size() )
	{
		return detail::Err( err, "floor edge sources: " + std::to_string( d.floorCuts.size() ) + " for " + std::to_string( d.floorVerts.size() ) + " floor vertices" );
	}
	for( uint32_t ci : d.floorCuts )
	{
		if( ci >= d.cuts.size() )
		{
			return detail::Err( err, "floor edge source out of range: " + std::to_string( ci ) );
		}
	}
	for( const Cut& cu : d.cuts )
	{
		if( cu.kind >= CUT_COUNT || ( cu.flags & ~CUT_FLAG_MASK ) || cu.prim < -1 || cu.prim >= static_cast<int64_t>( d.prims.size() ) ||
		    cu.side < -1 || !std::isfinite( cu.normal[0] ) || !std::isfinite( cu.normal[1] ) || !std::isfinite( cu.normal[2] ) ||
		    !std::isfinite( cu.dist ) )
		{
			return detail::Err( err, "bad cut source (kind " + std::to_string( cu.kind ) + ", prim " + std::to_string( cu.prim ) + ")" );
		}
	}
	for( const Prim& pm : d.prims )
	{
		bool finite = true;
		for( int k = 0; k < 3; k++ )
		{
			finite = finite && std::isfinite( pm.mins[k] ) && std::isfinite( pm.maxs[k] ) && std::isfinite( pm.centroid[k] );
		}
		if( pm.type >= PRIM_COUNT || pm.entity < -1 || pm.brush < -1 || pm.sides < 0 || !finite )
		{
			return detail::Err( err, "bad cut source primitive (entity " + std::to_string( pm.entity ) + ", brush " + std::to_string( pm.brush ) + ")" );
		}
	}
	for( Vec3& v : d.vertices )
	{
		v.x = Canon( v.x );
		v.y = Canon( v.y );
		v.z = Canon( v.z );
	}
	// floors: each polygon rotated to its smallest vertex, turned counter-clockwise seen from above (vertical ones: the
	// smaller neighbour second), polygons sorted by area then vertex sequence; vertices merged by coordinates and
	// renumbered in first use. Flat arrays only (the game runs this on enable).
	const size_t nv = d.vertices.size();
	auto vert = [&]( uint32_t vi ) { return vi < nv ? d.vertices[vi] : Vec3(); };
	std::vector<uint32_t> seq( static_cast<size_t>( floorVertTotal ) );
	std::vector<uint32_t> seqFirst( d.floors.size() );
	// issue 11: the edge sources go with their edges: cseq[at + i] is the source of the edge from seq[at + i] to the next
	const bool hasCuts = !d.floorCuts.empty();
	std::vector<uint32_t> cseq( hasCuts ? seq.size() : 0 );
	{
		uint32_t at = 0;
		for( size_t fi = 0; fi < d.floors.size(); fi++ )
		{
			const Floor& f = d.floors[fi];
			const uint32_t n = f.count;
			seqFirst[fi] = at;
			const uint32_t* src = d.floorVerts.data() + f.first;
			uint32_t m = 0;
			double a2 = 0;
			for( uint32_t i = 0; i < n; i++ )
			{
				const Vec3 a = vert( src[i] );
				const Vec3 b = vert( src[( i + 1 ) % n] );
				a2 += static_cast<double>( a.x ) * static_cast<double>( b.y ) - static_cast<double>( b.x ) * static_cast<double>( a.y );
				if( i && detail::Less( a, vert( src[m] ) ) )
				{
					m = i;
				}
			}
			bool reverse = a2 < 0;
			if( a2 == 0 && n >= 3 )
			{
				reverse = detail::Less( vert( src[( m + n - 1 ) % n] ), vert( src[( m + 1 ) % n] ) );
			}
			for( uint32_t i = 0; i < n; i++ )
			{
				// fewer than 3 vertices: from the smallest (a 2-vertex floor in either order gives one sequence)
				seq[at + i] = n >= 3 ? ( reverse ? src[( m + n - i ) % n] : src[( m + i ) % n] ) : src[( m + i ) % n];
				if( hasCuts )
				{
					// issue 11: turned, new edge i runs from old vertex m - i to m - i - 1, the old edge m - i - 1 reversed
					const uint64_t e = ( n >= 3 && reverse ) ? ( static_cast<uint64_t>( m ) + 2ull * n - 1 - i ) % n : ( static_cast<uint64_t>( m ) + i ) % n;
					cseq[at + i] = d.floorCuts[static_cast<size_t>( f.first ) + static_cast<size_t>( e )];
				}
			}
			at += n;
		}
	}
	std::vector<uint32_t> order( d.floors.size() );
	auto seqLess = [&]( uint32_t x, uint32_t y ) {
		const Floor& fx = d.floors[x];
		const Floor& fy = d.floors[y];
		if( fx.area != fy.area )
		{
			return fx.area < fy.area;
		}
		const uint32_t n = ( std::min )( fx.count, fy.count );
		for( uint32_t i = 0; i < n; i++ )
		{
			const Vec3 a = vert( seq[seqFirst[x] + i] ), b = vert( seq[seqFirst[y] + i] );
			if( !detail::Same( a, b ) )
			{
				return detail::Less( a, b );
			}
		}
		return fx.count < fy.count;
	};
	{
		// a counting sort on the area (stable), then each area's few polygons by their vertex sequences: the same order
		// as one stable sort on the whole key, without its cost at 200k floors
		const size_t na = d.areas.size();
		bool inRange = true;
		for( const Floor& f : d.floors )
		{
			inRange &= f.area >= 0 && static_cast<size_t>( f.area ) < na;
		}
		for( size_t i = 0; i < order.size(); i++ )
		{
			order[i] = static_cast<uint32_t>( i );
		}
		bool grouped = inRange;
		for( size_t i = 1; grouped && i < d.floors.size(); i++ )
		{
			grouped = d.floors[i - 1].area <= d.floors[i].area;
		}
		if( grouped )
		{
			// already grouped by area, ascending (the tool's and the game's floors): each run sorted in place
			for( size_t i = 0; i < order.size(); )
			{
				size_t j = i + 1;
				while( j < order.size() && d.floors[j].area == d.floors[i].area )
				{
					j++;
				}
				if( j - i > 1 )
				{
					std::stable_sort( order.begin() + static_cast<std::ptrdiff_t>( i ), order.begin() + static_cast<std::ptrdiff_t>( j ), seqLess );
				}
				i = j;
			}
		}
		else if( !inRange )
		{
			std::stable_sort( order.begin(), order.end(), seqLess );
		}
		else
		{
			std::vector<uint32_t> first( na + 1, 0 );
			for( const Floor& f : d.floors )
			{
				first[static_cast<size_t>( f.area ) + 1]++;
			}
			for( size_t a = 0; a < na; a++ )
			{
				first[a + 1] += first[a];
			}
			std::vector<uint32_t> at( first.begin(), first.end() - 1 );
			for( size_t i = 0; i < d.floors.size(); i++ )
			{
				order[at[static_cast<size_t>( d.floors[i].area )]++] = static_cast<uint32_t>( i );
			}
			for( size_t a = 0; a < na; a++ )
			{
				if( first[a + 1] - first[a] > 1 )
				{
					std::stable_sort( order.begin() + first[a], order.begin() + first[a + 1], seqLess );
				}
			}
		}
	}
	AASVIS_STAGE( "normalize.floors" );
	// vertices with equal coordinates share one group (sorted by coordinates: no hashing)
	std::vector<uint32_t> group( nv, UINT32_MAX );
	{
		std::vector<uint32_t> used;
		used.reserve( nv );
		std::vector<uint8_t> seen( nv, 0 );
		for( uint32_t vi : seq )
		{
			if( vi < nv && !seen[vi] )
			{
				seen[vi] = 1;
				used.push_back( vi );
			}
		}
		// equal coordinates = equal bits after Canon: sort integer keys (only equality matters, the groups are
		// renumbered by first use below)
		struct VKey
		{
			uint64_t xy;
			uint32_t z, idx;
		};
		std::vector<VKey> keys( used.size() );
		for( size_t i = 0; i < used.size(); i++ )
		{
			const Vec3& v = d.vertices[used[i]];
			keys[i].xy = ( static_cast<uint64_t>( detail::FloatBits( v.x ) ) << 32 ) | detail::FloatBits( v.y );
			keys[i].z = detail::FloatBits( v.z );
			keys[i].idx = used[i];
		}
		std::sort( keys.begin(), keys.end(), []( const VKey& a, const VKey& b ) {
			return a.xy != b.xy ? a.xy < b.xy : ( a.z != b.z ? a.z < b.z : a.idx < b.idx );
		} );
		uint32_t g = 0;
		for( size_t i = 0; i < keys.size(); i++ )
		{
			if( i && ( keys[i].xy != keys[i - 1].xy || keys[i].z != keys[i - 1].z ) )
			{
				g++;
			}
			group[keys[i].idx] = g;
		}
	}
	AASVIS_STAGE( "normalize.vertexGroups" );
	std::vector<uint32_t> newId( nv, UINT32_MAX );
	std::vector<Vec3> vertices;
	vertices.reserve( nv );
	std::vector<uint32_t> floorVerts;
	floorVerts.reserve( seq.size() );
	std::vector<Floor> floors;
	floors.reserve( d.floors.size() );
	std::vector<uint32_t> floorCuts;
	floorCuts.reserve( cseq.size() );
	for( uint32_t fi : order )
	{
		Floor f = d.floors[fi];
		const uint32_t first = static_cast<uint32_t>( floorVerts.size() );
		for( uint32_t i = 0; i < f.count; i++ )
		{
			if( hasCuts )
			{
				floorCuts.push_back( cseq[seqFirst[fi] + i] );    // issue 11
			}
			const uint32_t vi = seq[seqFirst[fi] + i];
			if( vi >= nv )
			{
				floorVerts.push_back( vi );    // out of range: Prepare refuses it
				continue;
			}
			uint32_t& id = newId[group[vi]];
			if( id == UINT32_MAX )
			{
				id = static_cast<uint32_t>( vertices.size() );
				vertices.push_back( d.vertices[vi] );
			}
			floorVerts.push_back( id );
		}
		f.first = first;
		floors.push_back( f );
	}
	d.vertices.swap( vertices );
	d.floorVerts.swap( floorVerts );
	d.floors.swap( floors );
	d.floorCuts.swap( floorCuts );

	AASVIS_STAGE( "normalize.vertices" );
	for( AreaIn& a : d.areas )
	{
		a.pos.x = Canon( a.pos.x );
		a.pos.y = Canon( a.pos.y );
		a.pos.z = Canon( a.pos.z );
	}
	for( Reach& r : d.reaches )
	{
		r.start.x = Canon( r.start.x );
		r.start.y = Canon( r.start.y );
		r.start.z = Canon( r.start.z );
		r.end.x = Canon( r.end.x );
		r.end.y = Canon( r.end.y );
		r.end.z = Canon( r.end.z );
	}
	{
		auto reachLess = []( const Reach& a, const Reach& b ) {
			if( a.from != b.from )
			{
				return a.from < b.from;
			}
			if( a.to != b.to )
			{
				return a.to < b.to;
			}
			if( a.type != b.type )
			{
				return a.type < b.type;
			}
			if( !detail::Same( a.start, b.start ) )
			{
				return detail::Less( a.start, b.start );
			}
			return detail::Less( a.end, b.end );
		};
		// a counting sort on from, then each area's few reaches by the whole key (the same order as one sort)
		const size_t na = d.areas.size();
		bool inRange = true;
		for( const Reach& r : d.reaches )
		{
			inRange &= r.from >= 0 && static_cast<size_t>( r.from ) < na;
		}
		bool grouped = inRange;
		for( size_t i = 1; grouped && i < d.reaches.size(); i++ )
		{
			grouped = d.reaches[i - 1].from <= d.reaches[i].from;
		}
		if( grouped )
		{
			// already grouped by from, ascending (the tool's and the game's lists): each area's run sorted in place
			for( size_t i = 0; i < d.reaches.size(); )
			{
				size_t j = i + 1;
				while( j < d.reaches.size() && d.reaches[j].from == d.reaches[i].from )
				{
					j++;
				}
				if( j - i > 1 )
				{
					std::sort( d.reaches.begin() + static_cast<std::ptrdiff_t>( i ), d.reaches.begin() + static_cast<std::ptrdiff_t>( j ), reachLess );
				}
				i = j;
			}
		}
		else if( !inRange )
		{
			std::sort( d.reaches.begin(), d.reaches.end(), reachLess );
		}
		else
		{
			std::vector<uint32_t> first( na + 1, 0 );
			for( const Reach& r : d.reaches )
			{
				first[static_cast<size_t>( r.from ) + 1]++;
			}
			for( size_t a = 0; a < na; a++ )
			{
				first[a + 1] += first[a];
			}
			std::vector<uint32_t> at( first.begin(), first.end() - 1 );
			std::vector<Reach> sorted( d.reaches.size() );
			for( const Reach& r : d.reaches )
			{
				sorted[at[static_cast<size_t>( r.from )]++] = r;
			}
			for( size_t a = 0; a < na; a++ )
			{
				if( first[a + 1] - first[a] > 1 )
				{
					std::sort( sorted.begin() + first[a], sorted.begin() + first[a + 1], reachLess );
				}
			}
			d.reaches.swap( sorted );
		}
	}
	AASVIS_STAGE( "normalize.reaches" );
	for( auto& p : d.adjacency )
	{
		if( p.first > p.second )
		{
			std::swap( p.first, p.second );
		}
	}
	{
		const size_t na = d.areas.size();
		bool inRange = true;
		for( const auto& p : d.adjacency )
		{
			inRange &= p.first >= 0 && static_cast<size_t>( p.first ) < na;
		}
		if( !inRange )
		{
			std::sort( d.adjacency.begin(), d.adjacency.end() );
		}
		else
		{
			std::vector<uint32_t> first( na + 1, 0 );
			for( const auto& p : d.adjacency )
			{
				first[static_cast<size_t>( p.first ) + 1]++;
			}
			for( size_t a = 0; a < na; a++ )
			{
				first[a + 1] += first[a];
			}
			std::vector<uint32_t> at( first.begin(), first.end() - 1 );
			std::vector<std::pair<int32_t, int32_t>> sorted( d.adjacency.size() );
			for( const auto& p : d.adjacency )
			{
				sorted[at[static_cast<size_t>( p.first )]++] = p;
			}
			for( size_t a = 0; a < na; a++ )
			{
				if( first[a + 1] - first[a] > 1 )
				{
					std::sort( sorted.begin() + first[a], sorted.begin() + first[a + 1] );
				}
			}
			d.adjacency.swap( sorted );
		}
	}
	d.adjacency.erase( std::unique( d.adjacency.begin(), d.adjacency.end() ), d.adjacency.end() );
	d.adjacency.erase( std::remove_if( d.adjacency.begin(), d.adjacency.end(),
	                                   []( const std::pair<int32_t, int32_t>& p ) { return p.first <= 0 || p.first == p.second; } ),
	                   d.adjacency.end() );
	AASVIS_STAGE( "normalize.adjacency" );
	for( Box& b : d.boxes )
	{
		for( int k = 0; k < 3; k++ )
		{
			b.mins[k] = Canon( b.mins[k] );
			b.maxs[k] = Canon( b.maxs[k] );
		}
	}
	std::sort( d.boxes.begin(), d.boxes.end(), []( const Box& a, const Box& b ) {
		if( a.area != b.area )
		{
			return a.area < b.area;
		}
		return std::lexicographical_compare( a.mins, a.mins + 3, b.mins, b.mins + 3 ) ||
		       ( std::equal( a.mins, a.mins + 3, b.mins ) && std::lexicographical_compare( a.maxs, a.maxs + 3, b.maxs, b.maxs + 3 ) );
	} );
	for( Seed& s : d.seeds )
	{
		s.pos.x = Canon( s.pos.x );
		s.pos.y = Canon( s.pos.y );
		s.pos.z = Canon( s.pos.z );
		for( char& c : s.cls )
		{
			if( static_cast<unsigned char>( c ) <= ' ' )
			{
				c = '_';
			}
		}
		if( s.cls.empty() )
		{
			s.cls = "_";
		}
	}
	std::sort( d.seeds.begin(), d.seeds.end(), []( const Seed& a, const Seed& b ) {
		if( a.kind != b.kind )
		{
			return a.kind < b.kind;
		}
		if( a.cls != b.cls )
		{
			return a.cls < b.cls;
		}
		return detail::Less( a.pos, b.pos );
	} );
	std::sort( d.dropped.begin(), d.dropped.end(), []( const Dropped& a, const Dropped& b ) {
		if( a.from != b.from )
		{
			return a.from < b.from;
		}
		if( a.to != b.to )
		{
			return a.to < b.to;
		}
		if( !detail::Same( a.start, b.start ) )
		{
			return detail::Less( a.start, b.start );
		}
		return detail::Less( a.end, b.end );
	} );
	for( std::string* s : { &d.map, &d.type } )
	{
		for( char& c : *s )
		{
			if( static_cast<unsigned char>( c ) <= ' ' )
			{
				c = '_';
			}
		}
		if( s->empty() )
		{
			*s = "_";
		}
	}
	detail::NormalizeCuts( d );
	return true;
}

// ------------------------------------------------------------------------------------------------------------------
// Prepare: the mask-independent part (graph, degrees, floor geometry, layers, seeds)
// ------------------------------------------------------------------------------------------------------------------
struct Poly
{
	int32_t area = 0;
	uint32_t first = 0, count = 0;              // into Data::floorVerts
	double nx = 0, ny = 0, nz = 0, d = 0;       // unit plane, nz >= 0 for floors
	double xyArea = 0;                          // |shoelace| / 2
	double cx = 0, cy = 0, cz = 0;              // centroid
	double minx = 0, miny = 0, maxx = 0, maxy = 0;
	float zmin = 0, zmax = 0;
	bool isFloor = false;                       // nz >= 0.1 and a positive area
};
struct Prepared
{
	int32_t numAreas = 0;
	// the graph: forward CSR (reach order = Data::reaches) and reverse CSR
	std::vector<uint32_t> outFirst, inFirst;
	std::vector<int32_t> outTo, inFrom;
	std::vector<uint32_t> outType, inType;
	std::vector<uint32_t> areaTF;
	std::vector<uint8_t> node, floorArea;
	std::vector<uint32_t> out, in, fly;
	// geometry
	std::vector<Poly> polys;                    // in Data::floors order (sorted by area)
	std::vector<uint32_t> areaPolyFirst, areaPolyCount;
	std::vector<double> floorU2;
	std::vector<Vec3> center;
	std::vector<float> zmin, zmax;
	std::vector<uint16_t> layer;
	std::vector<int32_t> seedArea;
	// XY grid of floor polygons
	double gridX0 = 0, gridY0 = 0, cell = 256;
	int32_t gridW = 0, gridH = 0;
	std::vector<uint32_t> cellFirst, cellPolys;
};

namespace detail
{
inline void PolyGeometry( const Data& d, Poly& p )
{
	const uint32_t n = p.count;
	double sx = 0, sy = 0, sz = 0, nx = 0, ny = 0, nz = 0, a2 = 0, cx = 0, cy = 0;
	p.minx = p.miny = 1e30;
	p.maxx = p.maxy = -1e30;
	p.zmin = 1e30f;
	p.zmax = -1e30f;
	for( uint32_t i = 0; i < n; i++ )
	{
		const Vec3& a = d.vertices[d.floorVerts[p.first + i]];
		const Vec3& b = d.vertices[d.floorVerts[p.first + ( i + 1 ) % n]];
		const double ax = a.x, ay = a.y, az = a.z, bx = b.x, by = b.y, bz = b.z;
		nx += ( ay - by ) * ( az + bz );
		ny += ( az - bz ) * ( ax + bx );
		nz += ( ax - bx ) * ( ay + by );
		const double cross = ax * by - bx * ay;
		a2 += cross;
		cx += ( ax + bx ) * cross;
		cy += ( ay + by ) * cross;
		sx += ax;
		sy += ay;
		sz += az;
		p.minx = ( std::min )( p.minx, ax );
		p.miny = ( std::min )( p.miny, ay );
		p.maxx = ( std::max )( p.maxx, ax );
		p.maxy = ( std::max )( p.maxy, ay );
		p.zmin = ( std::min )( p.zmin, a.z );
		p.zmax = ( std::max )( p.zmax, a.z );
	}
	const double len = std::sqrt( nx * nx + ny * ny + nz * nz );
	if( len > 0 )
	{
		nx /= len;
		ny /= len;
		nz /= len;
	}
	if( nz < 0 )
	{
		nx = -nx;
		ny = -ny;
		nz = -nz;
	}
	p.nx = nx;
	p.ny = ny;
	p.nz = nz;
	const double dn = n ? static_cast<double>( n ) : 1.0;
	p.d = nx * ( sx / dn ) + ny * ( sy / dn ) + nz * ( sz / dn );
	p.xyArea = std::fabs( a2 ) * 0.5;
	p.isFloor = n >= 3 && nz >= 0.1 && p.xyArea > 1e-9;
	if( p.isFloor )
	{
		p.cx = cx / ( 3.0 * a2 );
		p.cy = cy / ( 3.0 * a2 );
		p.cz = ( p.d - nx * p.cx - ny * p.cy ) / nz;
	}
	else
	{
		p.cx = sx / dn;
		p.cy = sy / dn;
		p.cz = sz / dn;
	}
}
inline double PlaneZ( const Poly& p, double x, double y )
{
	return ( p.d - p.nx * x - p.ny * y ) / p.nz;
}
// signed side of (x, y) against every edge of a counter-clockwise polygon: the smallest distance inside (> 0), or the
// distance outside (< 0, to the nearest edge or vertex)
inline double InsideDistance( const Data& d, const Poly& p, double x, double y )
{
	double inside = 1e30, outside = 1e30;
	bool out = false;
	const uint32_t n = p.count;
	for( uint32_t i = 0; i < n; i++ )
	{
		const Vec3& a = d.vertices[d.floorVerts[p.first + i]];
		const Vec3& b = d.vertices[d.floorVerts[p.first + ( i + 1 ) % n]];
		const double ex = static_cast<double>( b.x ) - a.x, ey = static_cast<double>( b.y ) - a.y;
		const double px = x - a.x, py = y - a.y;
		const double el = std::sqrt( ex * ex + ey * ey );
		if( el <= 0 )
		{
			continue;
		}
		const double side = ( ex * py - ey * px ) / el;    // > 0 left of the edge = inside for counter-clockwise
		if( side < 0 )
		{
			out = true;
		}
		inside = ( std::min )( inside, side );
		double t = ( px * ex + py * ey ) / ( el * el );
		t = t < 0 ? 0 : ( t > 1 ? 1 : t );
		const double qx = px - t * ex, qy = py - t * ey;
		outside = ( std::min )( outside, std::sqrt( qx * qx + qy * qy ) );
	}
	return out ? -outside : inside;
}
} // namespace detail

// (x, y) more than margin inside every edge of a counter-clockwise polygon: InsideDistance( ... ) > margin without
// a square root (side = cross / |edge| > margin <=> cross > 0 and cross^2 > margin^2 |edge|^2)
inline bool StrictlyInside( const Data& d, const Poly& p, double x, double y, double margin )
{
	const uint32_t n = p.count;
	bool any = false;
	for( uint32_t i = 0; i < n; i++ )
	{
		const Vec3& a = d.vertices[d.floorVerts[p.first + i]];
		const Vec3& b = d.vertices[d.floorVerts[p.first + ( i + 1 ) % n]];
		const double ex = static_cast<double>( b.x ) - a.x, ey = static_cast<double>( b.y ) - a.y;
		const double el2 = ex * ex + ey * ey;
		if( el2 <= 0 )
		{
			continue;
		}
		const double cross = ex * ( y - a.y ) - ey * ( x - a.x );
		if( cross <= 0 || cross * cross <= margin * margin * el2 )
		{
			return false;
		}
		any = true;
	}
	return any;
}
// floor z of an area at (x, y): the highest of its floor polygons holding the point, else the nearest polygon's plane
inline bool FloorZAt( const Data& d, const Prepared& p, int32_t area, double x, double y, double& z )
{
	if( area <= 0 || area >= p.numAreas )
	{
		return false;
	}
	const size_t a = static_cast<size_t>( area );
	double bestIn = -1e30, bestDist = 1e30, bestOut = 0;
	bool in = false, any = false;
	for( uint32_t i = 0; i < p.areaPolyCount[a]; i++ )
	{
		const Poly& q = p.polys[p.areaPolyFirst[a] + i];
		if( !q.isFloor )
		{
			continue;
		}
		const double s = detail::InsideDistance( d, q, x, y );
		const double zz = detail::PlaneZ( q, x, y );
		if( s >= 0 )
		{
			if( !in || zz > bestIn )
			{
				bestIn = zz;
			}
			in = true;
		}
		else if( !any || -s < bestDist )
		{
			bestDist = -s;
			bestOut = zz;
		}
		any = true;
	}
	if( !any )
	{
		return false;
	}
	z = in ? bestIn : bestOut;
	return true;
}

inline bool Prepare( const Data& d, Prepared& p, std::string* err )
{
	p = Prepared();
	if( d.areas.empty() )
	{
		return detail::Err( err, "no areas" );
	}
	if( d.areas.size() > static_cast<size_t>( INT32_MAX ) )
	{
		return detail::Err( err, "too many areas" );
	}
	const int32_t n = static_cast<int32_t>( d.areas.size() );
	const size_t un = d.areas.size();
	p.numAreas = n;
	for( const Reach& r : d.reaches )
	{
		if( r.from <= 0 || r.from >= n || r.to <= 0 || r.to >= n )
		{
			return detail::Err( err, "reach area out of range: " + std::to_string( r.from ) + " -> " + std::to_string( r.to ) );
		}
	}
	for( size_t i = 1; i < d.reaches.size(); i++ )
	{
		if( d.reaches[i].from < d.reaches[i - 1].from )
		{
			return detail::Err( err, "reaches not normalized (call Normalize)" );
		}
	}
	if( static_cast<uint64_t>( d.floorVerts.size() ) > MAX_FLOOR_VERTS )
	{
		return detail::Err( err, "floor vertices pass 2^32" );    // issue 7: Floor::first is 32 bits
	}
	for( const Floor& f : d.floors )
	{
		if( f.area <= 0 || f.area >= n || f.first > d.floorVerts.size() || f.count > d.floorVerts.size() - f.first )
		{
			return detail::Err( err, "floor polygon out of range" );
		}
		for( uint32_t i = 0; i < f.count; i++ )
		{
			if( d.floorVerts[f.first + i] >= d.vertices.size() )
			{
				return detail::Err( err, "floor vertex out of range" );
			}
		}
	}
	for( size_t i = 1; i < d.floors.size(); i++ )
	{
		if( d.floors[i].area < d.floors[i - 1].area )
		{
			return detail::Err( err, "floors not normalized (call Normalize)" );
		}
	}
	if( !d.split.empty() && d.split.size() != un )
	{
		return detail::Err( err, "split size differs from the area count" );
	}
	AASVIS_STAGE( "prepare.check" );
	// graph
	p.outFirst.assign( un + 1, 0 );
	p.inFirst.assign( un + 1, 0 );
	for( const Reach& r : d.reaches )
	{
		p.outFirst[static_cast<size_t>( r.from ) + 1]++;
		p.inFirst[static_cast<size_t>( r.to ) + 1]++;
	}
	for( size_t i = 0; i < un; i++ )
	{
		p.outFirst[i + 1] += p.outFirst[i];
		p.inFirst[i + 1] += p.inFirst[i];
	}
	const size_t m = d.reaches.size();
	p.outTo.resize( m );
	p.outType.resize( m );
	p.inFrom.resize( m );
	p.inType.resize( m );
	std::vector<uint32_t> fill( p.inFirst.begin(), p.inFirst.end() - 1 );
	for( size_t e = 0; e < m; e++ )
	{
		const Reach& r = d.reaches[e];
		p.outTo[e] = r.to;
		p.outType[e] = r.type;
		const uint32_t k = fill[static_cast<size_t>( r.to )]++;
		p.inFrom[k] = r.from;
		p.inType[k] = r.type;
	}
	p.areaTF.resize( un );
	p.node.assign( un, 0 );
	p.floorArea.assign( un, 0 );
	p.out.assign( un, 0 );
	p.in.assign( un, 0 );
	p.fly.assign( un, 0 );
	for( size_t a = 0; a < un; a++ )
	{
		const AreaIn& ai = d.areas[a];
		p.areaTF[a] = ai.travelFlags ? ai.travelFlags : ( ( ai.contents & AV_CONTENTS_WATER ) ? AV_TFL_WATER : AV_TFL_AIR );
		p.floorArea[a] = ( a > 0 && ( ai.flags & AV_AREA_FLOOR ) ) ? 1 : 0;
		p.out[a] = ai.flyOut + ( p.outFirst[a + 1] - p.outFirst[a] );
		p.in[a] = ai.flyIn + ( p.inFirst[a + 1] - p.inFirst[a] );
		p.fly[a] = ai.flyOut;
	}
	for( const Reach& r : d.reaches )
	{
		// a listed reach of any type makes both ends graph nodes (a game listing fly reaches for a flyer's mask adds
		// air areas; the overlay lists no fly reach)
		p.node[static_cast<size_t>( r.from )] = 1;
		p.node[static_cast<size_t>( r.to )] = 1;
		if( r.type & AV_TFL_FLY )
		{
			p.fly[static_cast<size_t>( r.from )]++;
		}
	}
	for( size_t a = 1; a < un; a++ )
	{
		const AreaIn& ai = d.areas[a];
		if( ( ai.flags & ( AV_AREA_FLOOR | AV_AREA_LADDER | AV_AREA_REACHABLE_WALK ) ) || ( ai.contents & AV_CONTENTS_WATER ) )
		{
			p.node[a] = 1;
		}
	}
	// geometry
	p.polys.resize( d.floors.size() );
	p.areaPolyFirst.assign( un, 0 );
	p.areaPolyCount.assign( un, 0 );
	for( size_t i = 0; i < d.floors.size(); i++ )
	{
		Poly& q = p.polys[i];
		q.area = d.floors[i].area;
		q.first = d.floors[i].first;
		q.count = d.floors[i].count;
		detail::PolyGeometry( d, q );
		const size_t a = static_cast<size_t>( q.area );
		if( p.areaPolyCount[a] == 0 )
		{
			p.areaPolyFirst[a] = static_cast<uint32_t>( i );
		}
		p.areaPolyCount[a]++;
	}
	p.floorU2.assign( un, 0 );
	p.center.assign( un, Vec3() );
	p.zmin.assign( un, 0 );
	p.zmax.assign( un, 0 );
	for( size_t a = 1; a < un; a++ )
	{
		double w = 0, cx = 0, cy = 0, cz = 0, vx = 0, vy = 0, vz = 0, vn = 0;
		float zlo = 1e30f, zhi = -1e30f;
		for( uint32_t i = 0; i < p.areaPolyCount[a]; i++ )
		{
			const Poly& q = p.polys[p.areaPolyFirst[a] + i];
			vx += q.cx;
			vy += q.cy;
			vz += q.cz;
			vn += 1;
			if( !q.isFloor )
			{
				continue;
			}
			w += q.xyArea;
			cx += q.xyArea * q.cx;
			cy += q.xyArea * q.cy;
			cz += q.xyArea * q.cz;
			zlo = ( std::min )( zlo, q.zmin );
			zhi = ( std::max )( zhi, q.zmax );
		}
		p.floorU2[a] = w;
		if( w > 0 )
		{
			p.center[a].x = detail::Canon( static_cast<float>( cx / w ) );
			p.center[a].y = detail::Canon( static_cast<float>( cy / w ) );
			p.center[a].z = detail::Canon( static_cast<float>( cz / w ) );
			p.zmin[a] = zlo;
			p.zmax[a] = zhi;
		}
		else if( d.areas[a].hasPos )
		{
			p.center[a] = d.areas[a].pos;
		}
		else if( vn > 0 )
		{
			p.center[a].x = detail::Canon( static_cast<float>( vx / vn ) );
			p.center[a].y = detail::Canon( static_cast<float>( vy / vn ) );
			p.center[a].z = detail::Canon( static_cast<float>( vz / vn ) );
		}
	}
	AASVIS_STAGE( "prepare.graphGeometry" );
	// grid of floor polygons
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	for( const Poly& q : p.polys )
	{
		if( q.isFloor )
		{
			x0 = ( std::min )( x0, q.minx );
			y0 = ( std::min )( y0, q.miny );
			x1 = ( std::max )( x1, q.maxx );
			y1 = ( std::max )( y1, q.maxy );
		}
	}
	if( x0 <= x1 )
	{
		p.cell = 256;
		while( ( ( x1 - x0 ) / p.cell + 2 ) * ( ( y1 - y0 ) / p.cell + 2 ) > 4.0e6 )
		{
			p.cell *= 2;
		}
		p.gridX0 = std::floor( x0 / p.cell ) * p.cell;
		p.gridY0 = std::floor( y0 / p.cell ) * p.cell;
		p.gridW = static_cast<int32_t>( std::floor( ( x1 - p.gridX0 ) / p.cell ) ) + 1;
		p.gridH = static_cast<int32_t>( std::floor( ( y1 - p.gridY0 ) / p.cell ) ) + 1;
		const size_t cells = static_cast<size_t>( p.gridW ) * static_cast<size_t>( p.gridH );
		p.cellFirst.assign( cells + 1, 0 );
		for( int pass = 0; pass < 2; pass++ )
		{
			std::vector<uint32_t> at;
			if( pass == 1 )
			{
				for( size_t c = 0; c < cells; c++ )
				{
					p.cellFirst[c + 1] += p.cellFirst[c];
				}
				p.cellPolys.resize( p.cellFirst[cells] );
				at.assign( p.cellFirst.begin(), p.cellFirst.end() - 1 );
			}
			for( size_t i = 0; i < p.polys.size(); i++ )
			{
				const Poly& q = p.polys[i];
				if( !q.isFloor )
				{
					continue;
				}
				const int32_t cx0 = static_cast<int32_t>( std::floor( ( q.minx - p.gridX0 ) / p.cell ) );
				const int32_t cy0 = static_cast<int32_t>( std::floor( ( q.miny - p.gridY0 ) / p.cell ) );
				const int32_t cx1 = static_cast<int32_t>( std::floor( ( q.maxx - p.gridX0 ) / p.cell ) );
				const int32_t cy1 = static_cast<int32_t>( std::floor( ( q.maxy - p.gridY0 ) / p.cell ) );
				for( int32_t gy = ( std::max )( cy0, 0 ); gy <= ( std::min )( cy1, p.gridH - 1 ); gy++ )
				{
					for( int32_t gx = ( std::max )( cx0, 0 ); gx <= ( std::min )( cx1, p.gridW - 1 ); gx++ )
					{
						const size_t c = static_cast<size_t>( gy ) * static_cast<size_t>( p.gridW ) + static_cast<size_t>( gx );
						if( pass == 0 )
						{
							p.cellFirst[c + 1]++;
						}
						else
						{
							p.cellPolys[at[c]++] = static_cast<uint32_t>( i );
						}
					}
				}
			}
		}
	}
	AASVIS_STAGE( "prepare.grid" );
	// layers: other floor areas whose floor strictly holds this area's floor centroid more than a step below it
	p.layer.assign( un, 0 );
	std::vector<int32_t> stamp( un, 0 );
	const double step = d.settings.step;
	auto cellOf = [&]( double x, double y, size_t& c ) {
		if( p.gridW <= 0 )
		{
			return false;
		}
		const int32_t gx = static_cast<int32_t>( std::floor( ( x - p.gridX0 ) / p.cell ) );
		const int32_t gy = static_cast<int32_t>( std::floor( ( y - p.gridY0 ) / p.cell ) );
		if( gx < 0 || gy < 0 || gx >= p.gridW || gy >= p.gridH )
		{
			return false;
		}
		c = static_cast<size_t>( gy ) * static_cast<size_t>( p.gridW ) + static_cast<size_t>( gx );
		return true;
	};
	for( size_t a = 1; a < un; a++ )
	{
		size_t c = 0;
		if( p.floorU2[a] <= 0 || !cellOf( p.center[a].x, p.center[a].y, c ) )
		{
			continue;
		}
		const double x = p.center[a].x, y = p.center[a].y, z = p.center[a].z;
		uint32_t count = 0;
		for( uint32_t k = p.cellFirst[c]; k < p.cellFirst[c + 1]; k++ )
		{
			const Poly& q = p.polys[p.cellPolys[k]];
			if( static_cast<size_t>( q.area ) == a || stamp[static_cast<size_t>( q.area )] == static_cast<int32_t>( a ) )
			{
				continue;
			}
			if( x <= q.minx || x >= q.maxx || y <= q.miny || y >= q.maxy )
			{
				continue;
			}
			if( detail::PlaneZ( q, x, y ) < z - step && StrictlyInside( d, q, x, y, 1e-6 ) )
			{
				stamp[static_cast<size_t>( q.area )] = static_cast<int32_t>( a );
				count++;
			}
		}
		p.layer[a] = static_cast<uint16_t>( ( std::min )( count, 65535u ) );
	}
	AASVIS_STAGE( "prepare.layers" );
	// seeds: the highest floor holding the seed's XY (within the box's half width) with its z in [z - fall, z + 4]; a
	// player start at any depth below (issue 7: the player falls onto it, where a monster above its fall height is off)
	const double reachXY = ( std::min )( ( std::min )( std::fabs( static_cast<double>( d.settings.boxMin[0] ) ), std::fabs( static_cast<double>( d.settings.boxMax[0] ) ) ),
	                                     ( std::min )( std::fabs( static_cast<double>( d.settings.boxMin[1] ) ), std::fabs( static_cast<double>( d.settings.boxMax[1] ) ) ) );
	p.seedArea.assign( d.seeds.size(), 0 );
	for( size_t s = 0; s < d.seeds.size(); s++ )
	{
		const Vec3& sp = d.seeds[s].pos;
		const double lowZ = d.seeds[s].kind == SEED_PLAYER ? -1e30 : static_cast<double>( sp.z ) - d.settings.fall;
		double bestZ = -1e30, bestD = 1e30;
		int32_t best = 0;
		if( p.gridW <= 0 )
		{
			continue;
		}
		const int32_t gx0 = static_cast<int32_t>( std::floor( ( sp.x - reachXY - p.gridX0 ) / p.cell ) );
		const int32_t gy0 = static_cast<int32_t>( std::floor( ( sp.y - reachXY - p.gridY0 ) / p.cell ) );
		const int32_t gx1 = static_cast<int32_t>( std::floor( ( sp.x + reachXY - p.gridX0 ) / p.cell ) );
		const int32_t gy1 = static_cast<int32_t>( std::floor( ( sp.y + reachXY - p.gridY0 ) / p.cell ) );
		for( int32_t gy = ( std::max )( gy0, 0 ); gy <= ( std::min )( gy1, p.gridH - 1 ); gy++ )
		{
			for( int32_t gx = ( std::max )( gx0, 0 ); gx <= ( std::min )( gx1, p.gridW - 1 ); gx++ )
			{
				const size_t c = static_cast<size_t>( gy ) * static_cast<size_t>( p.gridW ) + static_cast<size_t>( gx );
				for( uint32_t k = p.cellFirst[c]; k < p.cellFirst[c + 1]; k++ )
				{
					const Poly& q = p.polys[p.cellPolys[k]];
					const double dist = detail::InsideDistance( d, q, sp.x, sp.y );
					const double out = dist >= 0 ? 0 : -dist;
					if( out > reachXY )
					{
						continue;
					}
					const double zz = detail::PlaneZ( q, sp.x, sp.y );
					if( zz < lowZ || zz > static_cast<double>( sp.z ) + 4.0 )
					{
						continue;
					}
					if( out < bestD - 1e-9 || ( out <= bestD + 1e-9 && ( zz > bestZ || ( zz == bestZ && q.area < best ) ) ) )
					{
						bestD = out;
						bestZ = zz;
						best = q.area;
					}
				}
			}
		}
		p.seedArea[s] = best;
	}
	return true;
}

// ------------------------------------------------------------------------------------------------------------------
// Components and classes under a travel-flag mask
// ------------------------------------------------------------------------------------------------------------------
struct Components
{
	std::vector<int32_t> comp;               // per area; -1 = not a graph node
	int32_t count = 0;
	std::vector<uint32_t> floorAreas, nodeAreas;
	std::vector<int32_t> minArea;
};
// the router's rule (AAS_routing.cpp): a reach is usable when its type and its start area's travel flags are inside
// the mask
inline bool Usable( const Prepared& p, uint32_t type, int32_t from, uint32_t mask )
{
	return ( type & ~mask ) == 0 && ( p.areaTF[static_cast<size_t>( from )] & ~mask ) == 0;
}
// the reaches from a to b: [first, last) in a's list (Data::reaches is sorted by from, then to)
inline void ReachRun( const Prepared& p, int32_t a, int32_t b, uint32_t& first, uint32_t& last )
{
	const size_t ua = static_cast<size_t>( a );
	const int32_t* lo = p.outTo.data() + p.outFirst[ua];
	const int32_t* hi = p.outTo.data() + p.outFirst[ua + 1];
	const int32_t* f = std::lower_bound( lo, hi, b );
	const int32_t* l = std::upper_bound( f, hi, b );
	first = static_cast<uint32_t>( f - p.outTo.data() );
	last = static_cast<uint32_t>( l - p.outTo.data() );
}
inline bool HasNonFlyReach( const Prepared& p, int32_t a, int32_t b )
{
	uint32_t f = 0, l = 0;
	ReachRun( p, a, b, f, l );
	for( uint32_t e = f; e < l; e++ )
	{
		if( !( p.outType[e] & AV_TFL_FLY ) )
		{
			return true;
		}
	}
	return false;
}
// iterative Tarjan, heap arrays only; numbered by floor areas (desc), then the lowest area: component 0 is the largest
inline Components StrongComponents( const Prepared& p, uint32_t mask )
{
	const size_t un = static_cast<size_t>( p.numAreas );
	Components c;
	c.comp.assign( un, -1 );
	std::vector<int32_t> index( un, -1 ), low( un, 0 ), raw( un, -1 );
	std::vector<uint8_t> on( un, 0 );
	std::vector<int32_t> stack;
	struct Frame
	{
		int32_t v;
		uint32_t e;
	};
	std::vector<Frame> call;
	int32_t counter = 0, rawCount = 0;
	for( size_t s = 1; s < un; s++ )
	{
		if( !p.node[s] || index[s] >= 0 )
		{
			continue;
		}
		index[s] = low[s] = counter++;
		stack.push_back( static_cast<int32_t>( s ) );
		on[s] = 1;
		call.push_back( { static_cast<int32_t>( s ), p.outFirst[s] } );
		while( !call.empty() )
		{
			const int32_t v = call.back().v;
			const size_t uv = static_cast<size_t>( v );
			const uint32_t e = call.back().e;
			if( e < p.outFirst[uv + 1] )
			{
				call.back().e = e + 1;
				if( !Usable( p, p.outType[e], v, mask ) )
				{
					continue;
				}
				const int32_t w = p.outTo[e];
				const size_t uw = static_cast<size_t>( w );
				if( index[uw] < 0 )
				{
					index[uw] = low[uw] = counter++;
					stack.push_back( w );
					on[uw] = 1;
					call.push_back( { w, p.outFirst[uw] } );
				}
				else if( on[uw] )
				{
					low[uv] = ( std::min )( low[uv], index[uw] );
				}
				continue;
			}
			call.pop_back();
			if( !call.empty() )
			{
				const size_t uu = static_cast<size_t>( call.back().v );
				low[uu] = ( std::min )( low[uu], low[uv] );
			}
			if( low[uv] == index[uv] )
			{
				for( ;; )
				{
					const int32_t w = stack.back();
					stack.pop_back();
					on[static_cast<size_t>( w )] = 0;
					raw[static_cast<size_t>( w )] = rawCount;
					if( w == v )
					{
						break;
					}
				}
				rawCount++;
			}
		}
	}
	std::vector<uint32_t> floors( static_cast<size_t>( rawCount ), 0 ), nodes( static_cast<size_t>( rawCount ), 0 );
	std::vector<int32_t> minA( static_cast<size_t>( rawCount ), INT32_MAX );
	for( size_t a = 1; a < un; a++ )
	{
		if( raw[a] < 0 )
		{
			continue;
		}
		const size_t r = static_cast<size_t>( raw[a] );
		floors[r] += p.floorArea[a];
		nodes[r]++;
		minA[r] = ( std::min )( minA[r], static_cast<int32_t>( a ) );
	}
	std::vector<int32_t> order( static_cast<size_t>( rawCount ) );
	for( int32_t i = 0; i < rawCount; i++ )
	{
		order[static_cast<size_t>( i )] = i;
	}
	std::sort( order.begin(), order.end(), [&]( int32_t x, int32_t y ) {
		const size_t ux = static_cast<size_t>( x ), uy = static_cast<size_t>( y );
		if( floors[ux] != floors[uy] )
		{
			return floors[ux] > floors[uy];
		}
		return minA[ux] < minA[uy];
	} );
	std::vector<int32_t> rank( static_cast<size_t>( rawCount ) );
	c.count = rawCount;
	c.floorAreas.resize( static_cast<size_t>( rawCount ) );
	c.nodeAreas.resize( static_cast<size_t>( rawCount ) );
	c.minArea.resize( static_cast<size_t>( rawCount ) );
	for( int32_t i = 0; i < rawCount; i++ )
	{
		const size_t o = static_cast<size_t>( order[static_cast<size_t>( i )] );
		rank[o] = i;
		c.floorAreas[static_cast<size_t>( i )] = floors[o];
		c.nodeAreas[static_cast<size_t>( i )] = nodes[o];
		c.minArea[static_cast<size_t>( i )] = minA[o];
	}
	for( size_t a = 1; a < un; a++ )
	{
		if( raw[a] >= 0 )
		{
			c.comp[a] = rank[static_cast<size_t>( raw[a] )];
		}
	}
	return c;
}
// weak components with a floor area (union-find over usable reaches)
inline int32_t WeakComponentCount( const Prepared& p, uint32_t mask )
{
	const size_t un = static_cast<size_t>( p.numAreas );
	std::vector<int32_t> parent( un );
	for( size_t a = 0; a < un; a++ )
	{
		parent[a] = static_cast<int32_t>( a );
	}
	auto find = [&]( int32_t x ) {
		while( parent[static_cast<size_t>( x )] != x )
		{
			parent[static_cast<size_t>( x )] = parent[static_cast<size_t>( parent[static_cast<size_t>( x )] )];
			x = parent[static_cast<size_t>( x )];
		}
		return x;
	};
	for( size_t a = 1; a < un; a++ )
	{
		for( uint32_t e = p.outFirst[a]; e < p.outFirst[a + 1]; e++ )
		{
			if( Usable( p, p.outType[e], static_cast<int32_t>( a ), mask ) )
			{
				const int32_t x = find( static_cast<int32_t>( a ) ), y = find( p.outTo[e] );
				if( x != y )
				{
					parent[static_cast<size_t>( ( std::max )( x, y ) )] = ( std::min )( x, y );
				}
			}
		}
	}
	std::vector<uint8_t> has( un, 0 );
	int32_t count = 0;
	for( size_t a = 1; a < un; a++ )
	{
		if( p.node[a] && p.floorArea[a] )
		{
			const size_t r = static_cast<size_t>( find( static_cast<int32_t>( a ) ) );
			if( !has[r] )
			{
				has[r] = 1;
				count++;
			}
		}
	}
	return count;
}
// the main set: the components holding a player start's floor area, else the largest (component 0)
inline std::vector<int32_t> MainComponents( const Data& d, const Prepared& p, const Components& c )
{
	std::vector<int32_t> main;
	for( size_t s = 0; s < d.seeds.size() && s < p.seedArea.size(); s++ )
	{
		const int32_t a = p.seedArea[s];
		if( d.seeds[s].kind == SEED_PLAYER && a > 0 && c.comp[static_cast<size_t>( a )] >= 0 )
		{
			main.push_back( c.comp[static_cast<size_t>( a )] );
		}
	}
	std::sort( main.begin(), main.end() );
	main.erase( std::unique( main.begin(), main.end() ), main.end() );
	if( main.empty() && c.count > 0 )
	{
		main.push_back( 0 );
	}
	return main;
}
// 3 main (both ways), 2 trap (reached from main, no way back), 1 entryOnly (reaches main, not reached), 0 island; -1
inline std::vector<int8_t> Classify( const Prepared& p, uint32_t mask, const Components& c, const std::vector<int32_t>& mainComps )
{
	const size_t un = static_cast<size_t>( p.numAreas );
	std::vector<uint8_t> isMain( static_cast<size_t>( c.count ), 0 );
	for( int32_t m : mainComps )
	{
		if( m >= 0 && m < c.count )
		{
			isMain[static_cast<size_t>( m )] = 1;
		}
	}
	std::vector<uint8_t> fwd( un, 0 ), back( un, 0 );
	std::vector<int32_t> queue;
	for( int pass = 0; pass < 2; pass++ )
	{
		std::vector<uint8_t>& seen = pass == 0 ? fwd : back;
		queue.clear();
		for( size_t a = 1; a < un; a++ )
		{
			if( c.comp[a] >= 0 && isMain[static_cast<size_t>( c.comp[a] )] )
			{
				seen[a] = 1;
				queue.push_back( static_cast<int32_t>( a ) );
			}
		}
		for( size_t qi = 0; qi < queue.size(); qi++ )
		{
			const size_t v = static_cast<size_t>( queue[qi] );
			if( pass == 0 )
			{
				for( uint32_t e = p.outFirst[v]; e < p.outFirst[v + 1]; e++ )
				{
					const size_t w = static_cast<size_t>( p.outTo[e] );
					if( !seen[w] && Usable( p, p.outType[e], static_cast<int32_t>( v ), mask ) )
					{
						seen[w] = 1;
						queue.push_back( static_cast<int32_t>( w ) );
					}
				}
			}
			else
			{
				for( uint32_t e = p.inFirst[v]; e < p.inFirst[v + 1]; e++ )
				{
					const int32_t from = p.inFrom[e];
					const size_t w = static_cast<size_t>( from );
					if( !seen[w] && Usable( p, p.inType[e], from, mask ) )
					{
						seen[w] = 1;
						queue.push_back( from );
					}
				}
			}
		}
	}
	std::vector<int8_t> cls( un, CLS_NONE );
	for( size_t a = 1; a < un; a++ )
	{
		if( c.comp[a] >= 0 )
		{
			cls[a] = static_cast<int8_t>( ( fwd[a] ? 2 : 0 ) + ( back[a] ? 1 : 0 ) );
		}
	}
	return cls;
}

// ------------------------------------------------------------------------------------------------------------------
// Analyze: components, classes, problems, summary
// ------------------------------------------------------------------------------------------------------------------
namespace detail
{
inline bool ProblemLess( const Problem& a, const Problem& b )
{
	if( a.level != b.level )
	{
		return a.level > b.level;
	}
	if( a.kind != b.kind )
	{
		return a.kind < b.kind;
	}
	if( a.score != b.score )
	{
		return a.score > b.score;
	}
	if( a.area != b.area )
	{
		return a.area < b.area;
	}
	if( a.other != b.other )
	{
		return a.other < b.other;
	}
	return Less( a.pos, b.pos );
}
// Issue 8 (Fable finding 1): the cap keeps max rows of a list sorted by ProblemLess, so one kind cannot starve the rest.
// startOff and startsApart (they explain the main set) first; then the levels in order (errors, warnings, infos), each
// whole while it fits; the level that does not fit shares the rows left among its kinds round-robin: each kind its best
// rows (by score) up to an equal share, a kind with fewer leaves the rest to the others, the last few go one each to
// the kinds first in the enum; the levels below get none. The kept rows stay in ProblemLess order.
inline void CapProblems( std::vector<Problem>& probs, size_t max )
{
	std::vector<uint8_t> keep( probs.size(), 0 );
	size_t left = max;
	for( size_t i = 0; i < probs.size() && left > 0; i++ )
	{
		if( probs[i].kind == K_STARTOFF || probs[i].kind == K_STARTSAPART )
		{
			keep[i] = 1;
			left--;
		}
	}
	for( size_t i = 0; i < probs.size() && left > 0; )
	{
		size_t j = i;
		std::array<size_t, K_COUNT> count = {}, take = {};
		while( j < probs.size() && probs[j].level == probs[i].level )
		{
			if( !keep[j] && probs[j].kind < K_COUNT )
			{
				count[probs[j].kind]++;
			}
			j++;
		}
		size_t lo = 0, hi = left;    // the share: the largest t with sum( min( count, t ) ) <= left
		while( lo < hi )
		{
			const size_t t = lo + ( hi - lo + 1 ) / 2;
			size_t sum = 0;
			for( size_t k : count )
			{
				sum += ( std::min )( k, t );
			}
			if( sum <= left )
			{
				lo = t;
			}
			else
			{
				hi = t - 1;
			}
		}
		size_t used = 0;
		for( size_t k = 0; k < K_COUNT; k++ )
		{
			take[k] = ( std::min )( count[k], lo );
			used += take[k];
		}
		for( size_t k = 0; k < K_COUNT && used < left; k++ )
		{
			if( take[k] < count[k] )
			{
				take[k]++;
				used++;
			}
		}
		for( size_t k = i; k < j; k++ )
		{
			if( !keep[k] && probs[k].kind < K_COUNT && take[probs[k].kind] > 0 )
			{
				keep[k] = 1;
				take[probs[k].kind]--;
			}
		}
		left -= ( std::min )( used, left );
		i = j;
	}
	size_t w = 0;
	for( size_t i = 0; i < probs.size(); i++ )
	{
		if( keep[i] )
		{
			probs[w++] = probs[i];
		}
	}
	probs.resize( w );
}
// a group of areas' floor-weighted centroid, and the group's area nearest it (ties: the lowest area)
inline int32_t RepArea( const Prepared& p, const int32_t* areas, size_t n )
{
	double w = 0, cx = 0, cy = 0, cz = 0;
	for( size_t i = 0; i < n; i++ )
	{
		const size_t a = static_cast<size_t>( areas[i] );
		w += p.floorU2[a];
		cx += p.floorU2[a] * p.center[a].x;
		cy += p.floorU2[a] * p.center[a].y;
		cz += p.floorU2[a] * p.center[a].z;
	}
	if( w <= 0 )
	{
		int32_t best = INT32_MAX;
		for( size_t i = 0; i < n; i++ )
		{
			best = ( std::min )( best, areas[i] );
		}
		return best;
	}
	cx /= w;
	cy /= w;
	cz /= w;
	int32_t best = 0;
	double bd = 1e300;
	for( size_t i = 0; i < n; i++ )
	{
		const size_t a = static_cast<size_t>( areas[i] );
		if( p.floorU2[a] <= 0 )
		{
			continue;
		}
		const double dx = p.center[a].x - cx, dy = p.center[a].y - cy, dz = p.center[a].z - cz;
		const double dd = dx * dx + dy * dy + dz * dz;
		if( dd < bd || ( dd == bd && areas[i] < best ) )
		{
			bd = dd;
			best = areas[i];
		}
	}
	return best;
}
// A component's place: its floor-weighted centroid when one of its floor polygons holds that point (z from that polygon's
// plane, the one nearest the centroid's height; ties: the lowest area), else the area nearest the centroid.
inline int32_t CompPlace( const Data& d, const Prepared& p, const int32_t* areas, size_t n, Vec3& pos )
{
	double w = 0, cx = 0, cy = 0, cz = 0;
	for( size_t i = 0; i < n; i++ )
	{
		const size_t a = static_cast<size_t>( areas[i] );
		w += p.floorU2[a];
		cx += p.floorU2[a] * p.center[a].x;
		cy += p.floorU2[a] * p.center[a].y;
		cz += p.floorU2[a] * p.center[a].z;
	}
	if( w > 0 )
	{
		cx /= w;
		cy /= w;
		cz /= w;
		int32_t best = 0;
		double bestDz = 1e300, bestZ = 0;
		for( size_t i = 0; i < n; i++ )
		{
			const size_t a = static_cast<size_t>( areas[i] );
			for( uint32_t k = 0; k < p.areaPolyCount[a]; k++ )
			{
				const Poly& q = p.polys[p.areaPolyFirst[a] + k];
				if( !q.isFloor || cx < q.minx || cx > q.maxx || cy < q.miny || cy > q.maxy || InsideDistance( d, q, cx, cy ) < 0 )
				{
					continue;
				}
				const double z = PlaneZ( q, cx, cy );
				const double dz = std::fabs( z - cz );
				if( dz < bestDz || ( dz == bestDz && areas[i] < best ) )
				{
					bestDz = dz;
					bestZ = z;
					best = areas[i];
				}
			}
		}
		if( best > 0 )
		{
			pos.x = Canon( static_cast<float>( cx ) );
			pos.y = Canon( static_cast<float>( cy ) );
			pos.z = Canon( static_cast<float>( bestZ ) );
			return best;
		}
	}
	const int32_t rep = RepArea( p, areas, n );
	pos = p.center[static_cast<size_t>( rep )];
	return rep;
}
inline Vec3 Mid( const Vec3& a, const Vec3& b )
{
	Vec3 m;
	m.x = Canon( static_cast<float>( ( static_cast<double>( a.x ) + b.x ) * 0.5 ) );
	m.y = Canon( static_cast<float>( ( static_cast<double>( a.y ) + b.y ) * 0.5 ) );
	m.z = Canon( static_cast<float>( ( static_cast<double>( a.z ) + b.z ) * 0.5 ) );
	return m;
}
} // namespace detail

inline uint64_t EstimateRamBytes( uint64_t areas )
{
	return areas * RAM_REF_BYTES / RAM_REF_AREAS;
}

inline void Analyze( const Data& d, const Prepared& p, const Options& o, Result& r )
{
	const size_t un = static_cast<size_t>( p.numAreas );
	r = Result();
	r.mask = o.mask;
	const Components comps = StrongComponents( p, o.mask );
	Components all;
	if( o.secondMask )
	{
		all = StrongComponents( p, o.secondMask );
	}
	else
	{
		all.comp.assign( un, -1 );
	}
	r.mainComps = MainComponents( d, p, comps );
	if( o.secondMask )
	{
		r.mainCompsAll = MainComponents( d, p, all );
	}
	const std::vector<int8_t> cls = Classify( p, o.mask, comps, r.mainComps );
	const std::vector<int8_t> clsAll = o.secondMask ? Classify( p, o.secondMask, all, r.mainCompsAll ) : std::vector<int8_t>( un, CLS_NONE );
	r.areas.resize( un );
	for( size_t a = 0; a < un; a++ )
	{
		AreaOut& ao = r.areas[a];
		ao.out = p.out[a];
		ao.in = p.in[a];
		ao.fly = p.fly[a];
		ao.comp = comps.comp[a];
		ao.compAll = all.comp[a];
		ao.cls = cls[a];
		ao.clsAll = clsAll[a];
		ao.layer = p.layer[a];
		ao.split = d.split.empty() ? 0 : d.split[a];
		ao.floor = p.floorU2[a];
		ao.c = p.center[a];
		ao.zmin = p.zmin[a];
		ao.zmax = p.zmax[a];
	}
	Summary& s = r.summary;
	std::vector<Problem> probs;
	auto add = [&]( int kind, int level, double score, int32_t area, const Vec3& pos, int64_t count, double floor, int64_t other, double value ) {
		Problem pr;
		pr.kind = static_cast<uint8_t>( kind );
		pr.level = static_cast<uint8_t>( level );
		pr.score = score;
		pr.area = area;
		pr.pos = pos;
		pr.count = count;
		pr.floor = floor;
		pr.other = other;
		pr.value = value;
		probs.push_back( pr );
	};
	AASVIS_STAGE( "analyze.componentsClasses" );
	// degrees: overCap, nearCap, airLeaf, travelTimes
	const uint32_t cap = d.settings.reachCap ? d.settings.reachCap : REACH_CAP_DEFAULT;
	const uint32_t nearCapAt = static_cast<uint32_t>( static_cast<uint64_t>( cap ) * 9u / 10u );
	int64_t travel = 0;
	for( size_t a = 1; a < un; a++ )
	{
		const AreaIn& ai = d.areas[a];
		s.areas++;
		s.floorAreas += p.floorArea[a];
		s.reaches += p.out[a];
		s.fly += p.fly[a];
		if( p.out[a] > static_cast<uint64_t>( s.maxOut ) )
		{
			s.maxOut = p.out[a];
			s.maxOutArea = static_cast<int64_t>( a );
		}
		if( p.in[a] > static_cast<uint64_t>( s.maxIn ) )
		{
			s.maxIn = p.in[a];
			s.maxInArea = static_cast<int64_t>( a );
		}
		if( ai.flags & ( AV_AREA_REACHABLE_WALK | AV_AREA_REACHABLE_FLY ) )
		{
			travel += static_cast<int64_t>( p.out[a] ) * static_cast<int64_t>( p.in[a] );
		}
		if( ai.contents & AV_CONTENTS_CLUSTERPORTAL )
		{
			s.portals++;
		}
		if( p.out[a] > cap )
		{
			add( K_OVERCAP, LEVEL_ERROR, p.out[a], static_cast<int32_t>( a ), p.center[a], 0, 0, -1, p.out[a] );
		}
		else if( p.out[a] >= nearCapAt )
		{
			add( K_NEARCAP, LEVEL_WARN, p.out[a], static_cast<int32_t>( a ), p.center[a], 0, 0, -1, p.out[a] );
		}
		if( d.settings.airTrigger && !( ai.flags & ( AV_AREA_FLOOR | AV_AREA_LADDER ) ) && !( ai.contents & AV_CONTENTS_WATER ) &&
		    p.out[a] > d.settings.airTrigger )
		{
			add( K_AIRLEAF, LEVEL_WARN, p.out[a], static_cast<int32_t>( a ), p.center[a], 0, 0, -1, p.out[a] );
		}
		if( !d.split.empty() && d.split[a] > 0 )
		{
			s.splitAreas++;
			s.splitGroups = ( std::max )( s.splitGroups, static_cast<int64_t>( d.split[a] ) );
		}
	}
	for( const Reach& re : d.reaches )
	{
		if( re.type == AV_TFL_WALK )
		{
			s.walk++;
		}
	}
	s.travelTimes = travel;
	if( travel > AV_MAX_AREA_TRAVEL_TIMES )
	{
		const size_t a = static_cast<size_t>( s.maxOutArea );
		add( K_TRAVELTIMES, LEVEL_ERROR, static_cast<double>( travel ), static_cast<int32_t>( a ), p.center[a], 0, 0, -1, static_cast<double>( travel ) );
	}
	{
		std::vector<int32_t> clusterIds;
		for( size_t a = 1; a < un; a++ )
		{
			if( d.areas[a].cluster > 0 )
			{
				clusterIds.push_back( d.areas[a].cluster );
			}
		}
		std::sort( clusterIds.begin(), clusterIds.end() );
		s.clusters = static_cast<int64_t>( std::unique( clusterIds.begin(), clusterIds.end() ) - clusterIds.begin() );
	}
	AASVIS_STAGE( "analyze.degrees" );
	// components: per-component area lists
	const size_t nc = static_cast<size_t>( comps.count );
	std::vector<uint32_t> compFirst( nc + 1, 0 );
	std::vector<int32_t> compAreas;
	std::vector<double> compU2( nc, 0 );
	for( size_t a = 1; a < un; a++ )
	{
		if( comps.comp[a] >= 0 )
		{
			compFirst[static_cast<size_t>( comps.comp[a] ) + 1]++;
			compU2[static_cast<size_t>( comps.comp[a] )] += p.floorU2[a];
		}
	}
	for( size_t i = 0; i < nc; i++ )
	{
		compFirst[i + 1] += compFirst[i];
	}
	compAreas.resize( compFirst[nc] );
	{
		std::vector<uint32_t> at( compFirst.begin(), compFirst.end() - 1 );
		for( size_t a = 1; a < un; a++ )
		{
			if( comps.comp[a] >= 0 )
			{
				compAreas[at[static_cast<size_t>( comps.comp[a] )]++] = static_cast<int32_t>( a );
			}
		}
	}
	auto big = [&]( size_t c ) { return comps.floorAreas[c] >= o.islandMinFloorAreas || compU2[c] >= o.islandMinFloorU2; };
	for( size_t c = 0; c < nc; c++ )
	{
		if( comps.floorAreas[c] > 0 )
		{
			s.comps++;
		}
	}
	for( size_t c = 0; c < static_cast<size_t>( all.count ); c++ )
	{
		if( all.floorAreas[c] > 0 )
		{
			s.compsAll++;
		}
	}
	s.weakComps = WeakComponentCount( p, o.mask );
	s.weakCompsAll = o.secondMask ? WeakComponentCount( p, o.secondMask ) : 0;
	double mainFloor = 0;
	for( size_t a = 1; a < un; a++ )
	{
		if( p.floorArea[a] && cls[a] == CLS_MAIN )
		{
			s.mainAreas++;
			mainFloor += p.floorU2[a];
		}
		if( p.floorArea[a] && clsAll[a] == CLS_MAIN )
		{
			s.mainAreasAll++;
		}
	}
	s.mainFloor = static_cast<int64_t>( std::llround( mainFloor ) );
	// issue 8 (the user's ruling of 2026-12-02, Fable finding 1): an island is a rock top, INFO, when no reach of any type
	// (the mask's or not: walk, drop, jump, ladder ...) has one end on it and the other off it, and no player start,
	// monster or aas_seed stands on it. Fly reaches count only under a fly mask: a type with fly reaches has one through
	// every face, the air above every floor (the overlay lists none); under a fly mask an unlisted one counts as leaving.
	// A walk-off reach a curtain removed (rbdmap's dropped list) counts too: that floor can be dropped into.
	std::vector<uint8_t> notRockTop( nc, 0 );
	for( size_t i = 0; i < d.seeds.size() && i < p.seedArea.size(); i++ )
	{
		const int32_t a = p.seedArea[i];
		if( a > 0 && comps.comp[static_cast<size_t>( a )] >= 0 )
		{
			notRockTop[static_cast<size_t>( comps.comp[static_cast<size_t>( a )] )] = 1;
		}
	}
	for( const Dropped& dr : d.dropped )
	{
		const int32_t ca = dr.from > 0 && dr.from < p.numAreas ? comps.comp[static_cast<size_t>( dr.from )] : -1;
		const int32_t cb = dr.to > 0 && dr.to < p.numAreas ? comps.comp[static_cast<size_t>( dr.to )] : -1;
		for( const int32_t cc : { ca, cb } )
		{
			if( cc >= 0 && ca != cb )
			{
				notRockTop[static_cast<size_t>( cc )] = 1;
			}
		}
	}
	auto sealed = [&]( int32_t c, const int32_t* areas, size_t na ) {
		const bool fly = ( o.mask & AV_TFL_FLY ) != 0;
		for( size_t i = 0; i < na; i++ )
		{
			const size_t v = static_cast<size_t>( areas[i] );
			if( fly && ( d.areas[v].flyOut || d.areas[v].flyIn ) )
			{
				return false;
			}
			for( uint32_t e = p.outFirst[v]; e < p.outFirst[v + 1]; e++ )
			{
				if( ( fly || !( p.outType[e] & AV_TFL_FLY ) ) && comps.comp[static_cast<size_t>( p.outTo[e] )] != c )
				{
					return false;
				}
			}
			for( uint32_t e = p.inFirst[v]; e < p.inFirst[v + 1]; e++ )
			{
				if( ( fly || !( p.inType[e] & AV_TFL_FLY ) ) && comps.comp[static_cast<size_t>( p.inFrom[e] )] != c )
				{
					return false;
				}
			}
		}
		return true;
	};
	for( size_t c = 0; c < nc; c++ )
	{
		if( comps.floorAreas[c] == 0 )
		{
			continue;
		}
		const int32_t* areas = compAreas.data() + compFirst[c];
		const size_t na = compFirst[c + 1] - compFirst[c];
		const int8_t k = cls[static_cast<size_t>( areas[0] )];
		if( k == CLS_MAIN || k == CLS_NONE )
		{
			continue;
		}
		const int kind = k == CLS_ISLAND ? K_ISLAND : ( k == CLS_TRAP ? K_TRAP : K_ENTRYONLY );
		Vec3 place;
		const int32_t rep = detail::CompPlace( d, p, areas, na, place );
		int64_t other = -1;
		if( kind == K_TRAP || kind == K_ENTRYONLY )
		{
			// the trap's entry from a fwd area (main first), the entryOnly region's exit into a back area (main first)
			int32_t bestMain = INT32_MAX, bestAny = INT32_MAX;
			for( size_t i = 0; i < na; i++ )
			{
				const size_t v = static_cast<size_t>( areas[i] );
				if( kind == K_TRAP )
				{
					for( uint32_t e = p.inFirst[v]; e < p.inFirst[v + 1]; e++ )
					{
						const int32_t u = p.inFrom[e];
						const size_t uu = static_cast<size_t>( u );
						if( comps.comp[uu] == static_cast<int32_t>( c ) || !Usable( p, p.inType[e], u, o.mask ) )
						{
							continue;
						}
						if( cls[uu] == CLS_MAIN )
						{
							bestMain = ( std::min )( bestMain, u );
						}
						else if( cls[uu] == CLS_TRAP )
						{
							bestAny = ( std::min )( bestAny, u );
						}
					}
				}
				else
				{
					for( uint32_t e = p.outFirst[v]; e < p.outFirst[v + 1]; e++ )
					{
						const int32_t w = p.outTo[e];
						const size_t uw = static_cast<size_t>( w );
						if( comps.comp[uw] == static_cast<int32_t>( c ) || !Usable( p, p.outType[e], static_cast<int32_t>( v ), o.mask ) )
						{
							continue;
						}
						if( cls[uw] == CLS_MAIN )
						{
							bestMain = ( std::min )( bestMain, w );
						}
						else if( cls[uw] == CLS_ENTRYONLY )
						{
							bestAny = ( std::min )( bestAny, w );
						}
					}
				}
			}
			other = bestMain != INT32_MAX ? bestMain : ( bestAny != INT32_MAX ? bestAny : -1 );
		}
		const bool isBig = big( c );
		const bool rockTop = kind == K_ISLAND && isBig && !notRockTop[c] && sealed( static_cast<int32_t>( c ), areas, na );
		add( rockTop ? K_SEALEDISLAND : kind, isBig && !rockTop ? LEVEL_WARN : LEVEL_INFO, compU2[c], rep, place,
		     static_cast<int64_t>( comps.floorAreas[c] ), compU2[c], other, clsAll[static_cast<size_t>( rep )] );
		if( !isBig )
		{
			s.smallIslands++;
		}
		else if( rockTop )
		{
			s.sealedIslands++;
		}
		else if( kind == K_ISLAND )
		{
			s.islands++;
		}
		else if( kind == K_TRAP )
		{
			s.traps++;
		}
		else
		{
			s.entryOnly++;
		}
	}
	AASVIS_STAGE( "analyze.componentProblems" );
	// seeds (issue 7): spawnOff for monsters only; monsterIsland one row a component (its monsters counted) on an island
	// or a trap, never on entryOnly floor (a monster there walks into the main set); the player starts give at most
	// one startOff INFO (none on this type's floor: the main set fell back to the largest) and one startsApart WARN
	auto onFloor = [&]( const Seed& sd, int32_t a ) {
		Vec3 pos = sd.pos;
		double z = 0;
		if( FloorZAt( d, p, a, sd.pos.x, sd.pos.y, z ) )
		{
			pos.z = detail::Canon( static_cast<float>( z ) );
		}
		return pos;
	};
	std::vector<uint32_t> monstersIn( nc, 0 );
	std::vector<size_t> firstMonster( nc, SIZE_MAX );
	int64_t players = 0, playersOn = 0;
	size_t firstPlayer = SIZE_MAX;
	for( size_t i = 0; i < d.seeds.size(); i++ )
	{
		const Seed& sd = d.seeds[i];
		const int32_t a = p.seedArea[i];
		if( sd.kind == SEED_OTHER )
		{
			continue;    // an aas_seed is the compiler's flood seed: it may float
		}
		if( sd.kind == SEED_PLAYER )
		{
			players++;
			firstPlayer = ( std::min )( firstPlayer, i );
			playersOn += ( a > 0 && comps.comp[static_cast<size_t>( a )] >= 0 ) ? 1 : 0;
			continue;
		}
		if( a <= 0 )
		{
			add( K_SPAWNOFF, LEVEL_WARN, 1, 0, sd.pos, 0, 0, -1, sd.kind );
			s.spawnsOff++;
			continue;
		}
		const size_t ua = static_cast<size_t>( a );
		if( comps.comp[ua] >= 0 && ( cls[ua] == CLS_ISLAND || cls[ua] == CLS_TRAP ) )
		{
			const size_t c = static_cast<size_t>( comps.comp[ua] );
			monstersIn[c]++;
			firstMonster[c] = ( std::min )( firstMonster[c], i );
		}
	}
	for( size_t c = 0; c < nc; c++ )
	{
		if( monstersIn[c] == 0 )
		{
			continue;
		}
		const size_t i = firstMonster[c];
		const int32_t a = p.seedArea[i];
		add( K_MONSTERISLAND, LEVEL_WARN, compU2[c], a, onFloor( d.seeds[i], a ), monstersIn[c], compU2[c], -1, cls[static_cast<size_t>( a )] );
		s.monsterIslands++;
	}
	if( players > 0 && playersOn == 0 )
	{
		add( K_STARTOFF, LEVEL_INFO, static_cast<double>( players ), 0, d.seeds[firstPlayer].pos, players, 0, -1, 0 );
	}
	if( playersOn > 0 && r.mainComps.size() > 1 )
	{
		// the first start (seed order) in the first and in the second of their components (0 = the largest), and how
		// many components hold a start
		size_t first = SIZE_MAX, second = SIZE_MAX;
		for( size_t i = 0; i < d.seeds.size(); i++ )
		{
			const int32_t a = p.seedArea[i];
			if( d.seeds[i].kind != SEED_PLAYER || a <= 0 )
			{
				continue;
			}
			const int32_t cc = comps.comp[static_cast<size_t>( a )];
			if( cc == r.mainComps[0] && first == SIZE_MAX )
			{
				first = i;
			}
			else if( cc == r.mainComps[1] && second == SIZE_MAX )
			{
				second = i;
			}
		}
		const int32_t a = p.seedArea[second];
		const double u2 = compU2[static_cast<size_t>( r.mainComps[1] )];
		add( K_STARTSAPART, LEVEL_WARN, u2, a, onFloor( d.seeds[second], a ), static_cast<int64_t>( r.mainComps.size() ), u2,
		     p.seedArea[first], static_cast<double>( playersOn ) );
	}
	AASVIS_STAGE( "analyze.seeds" );
	// seamGap and highStep candidates, merged per component pair within mergeRadius
	std::vector<Problem> localProblems;
	auto addLocal = [&]( int kind, int level, double score, int32_t area, const Vec3& pos, double floor, int64_t other, double value ) {
		Problem pr;
		pr.kind = static_cast<uint8_t>( kind );
		pr.level = static_cast<uint8_t>( level );
		pr.score = score;
		pr.area = area;
		pr.pos = pos;
		pr.count = 1;
		pr.floor = floor;
		pr.other = other;
		pr.value = value;
		localProblems.push_back( pr );
	};
	const double step = d.settings.step, barrier = d.settings.barrier;
	for( const auto& pr : d.adjacency )
	{
		const size_t a = static_cast<size_t>( pr.first ), b = static_cast<size_t>( pr.second );
		if( a >= un || b >= un || !p.floorArea[a] || !p.floorArea[b] || p.floorU2[a] <= 0 || p.floorU2[b] <= 0 )
		{
			continue;
		}
		if( HasNonFlyReach( p, pr.first, pr.second ) || HasNonFlyReach( p, pr.second, pr.first ) )
		{
			continue;
		}
		const double gap = ( std::max )( static_cast<double>( ( std::max )( p.zmin[a], p.zmin[b] ) ) - ( std::min )( p.zmax[a], p.zmax[b] ), 0.0 );
		if( gap > step )
		{
			continue;
		}
		// the floors must share a boundary: floor edges of the two areas on one line (within SEAM_TOUCH u, XY) overlapping
		// by SEAM_MIN_LEN u or more, the heights there within a step. Floors on both sides of a wall share a face above the
		// wall, not a seam; floors meeting at a corner only are not a seam either.
		double total = 0, bestLen = 0, bestDz = 0;
		Vec3 at;
		for( uint32_t i = 0; i < p.areaPolyCount[a]; i++ )
		{
			const Poly& qa = p.polys[p.areaPolyFirst[a] + i];
			if( !qa.isFloor )
			{
				continue;
			}
			for( uint32_t x = 0; x < qa.count; x++ )
			{
				const Vec3& a0 = d.vertices[d.floorVerts[qa.first + x]];
				const Vec3& a1 = d.vertices[d.floorVerts[qa.first + ( x + 1 ) % qa.count]];
				const double ux0 = static_cast<double>( a1.x ) - a0.x, uy0 = static_cast<double>( a1.y ) - a0.y;
				const double len = std::sqrt( ux0 * ux0 + uy0 * uy0 );
				if( len <= 0 )
				{
					continue;
				}
				const double ux = ux0 / len, uy = uy0 / len;
				for( uint32_t j = 0; j < p.areaPolyCount[b]; j++ )
				{
					const Poly& qb = p.polys[p.areaPolyFirst[b] + j];
					if( !qb.isFloor )
					{
						continue;
					}
					for( uint32_t y = 0; y < qb.count; y++ )
					{
						const Vec3& b0 = d.vertices[d.floorVerts[qb.first + y]];
						const Vec3& b1 = d.vertices[d.floorVerts[qb.first + ( y + 1 ) % qb.count]];
						const double n0 = ( static_cast<double>( b0.x ) - a0.x ) * -uy + ( static_cast<double>( b0.y ) - a0.y ) * ux;
						const double n1 = ( static_cast<double>( b1.x ) - a0.x ) * -uy + ( static_cast<double>( b1.y ) - a0.y ) * ux;
						if( std::fabs( n0 ) > SEAM_TOUCH || std::fabs( n1 ) > SEAM_TOUCH )
						{
							continue;
						}
						const double t0 = ( static_cast<double>( b0.x ) - a0.x ) * ux + ( static_cast<double>( b0.y ) - a0.y ) * uy;
						const double t1 = ( static_cast<double>( b1.x ) - a0.x ) * ux + ( static_cast<double>( b1.y ) - a0.y ) * uy;
						const double lo = ( std::max )( 0.0, ( std::min )( t0, t1 ) ), hi = ( std::min )( len, ( std::max )( t0, t1 ) );
						if( hi - lo <= 0 || t0 == t1 )
						{
							continue;
						}
						const double tm = ( lo + hi ) * 0.5;
						const double za = a0.z + ( static_cast<double>( a1.z ) - a0.z ) * ( tm / len );
						const double zb = b0.z + ( static_cast<double>( b1.z ) - b0.z ) * ( ( tm - t0 ) / ( t1 - t0 ) );
						const double dz = std::fabs( za - zb );
						if( dz > step )
						{
							continue;
						}
						total += hi - lo;
						if( hi - lo > bestLen )
						{
							bestLen = hi - lo;
							bestDz = dz;
							at.x = detail::Canon( static_cast<float>( a0.x + ux * tm ) );
							at.y = detail::Canon( static_cast<float>( a0.y + uy * tm ) );
							at.z = detail::Canon( static_cast<float>( ( za + zb ) * 0.5 ) );
						}
					}
				}
			}
		}
		if( total < SEAM_MIN_LEN )
		{
			continue;
		}
		addLocal( K_SEAMGAP, LEVEL_WARN, p.floorU2[a] + p.floorU2[b], pr.first, at, total, pr.second, bestDz );
	}
	{
		AASVIS_STAGE( "analyze.seamGap" );
		// the non-fly reaches between two floor areas, one group an unordered pair (lo < hi): lo -> hi first, then
		// hi -> lo, each in list order; found from the sorted lists, no global sort
		struct Cand
		{
			uint32_t e;
		};
		std::vector<Cand> cands;
		std::vector<std::pair<int32_t, int32_t>> groupPairs;
		std::vector<uint32_t> groupFirst;
		auto nonFly = [&]( uint32_t f, uint32_t l ) {
			for( uint32_t e = f; e < l; e++ )
			{
				if( !( p.outType[e] & AV_TFL_FLY ) )
				{
					return true;
				}
			}
			return false;
		};
		for( size_t ua = 1; ua < un; ua++ )
		{
			if( !p.floorArea[ua] )
			{
				continue;
			}
			const int32_t a = static_cast<int32_t>( ua );
			for( uint32_t e = p.outFirst[ua]; e < p.outFirst[ua + 1]; )
			{
				const int32_t b = p.outTo[e];
				uint32_t runEnd = e;
				while( runEnd < p.outFirst[ua + 1] && p.outTo[runEnd] == b )
				{
					runEnd++;
				}
				const uint32_t runFirst = e;
				e = runEnd;
				if( b == a || !p.floorArea[static_cast<size_t>( b )] || !nonFly( runFirst, runEnd ) )
				{
					continue;
				}
				uint32_t revFirst = 0, revEnd = 0;
				ReachRun( p, b, a, revFirst, revEnd );
				const bool rev = nonFly( revFirst, revEnd );
				if( a > b && rev )
				{
					continue;    // the pair is taken from b's side
				}
				groupFirst.push_back( static_cast<uint32_t>( cands.size() ) );
				groupPairs.emplace_back( ( std::min )( a, b ), ( std::max )( a, b ) );
				const uint32_t f1 = a < b ? runFirst : revFirst, l1 = a < b ? runEnd : revEnd;
				const uint32_t f2 = a < b ? revFirst : runFirst, l2 = a < b ? revEnd : runEnd;
				for( uint32_t k = f1; k < l1; k++ )
				{
					if( !( p.outType[k] & AV_TFL_FLY ) )
					{
						cands.push_back( { k } );
					}
				}
				for( uint32_t k = f2; k < l2; k++ )
				{
					if( !( p.outType[k] & AV_TFL_FLY ) )
					{
						cands.push_back( { k } );
					}
				}
			}
		}
		groupFirst.push_back( static_cast<uint32_t>( cands.size() ) );
		auto reachDz = [&]( const Reach& re ) {
			double z0 = re.start.z, z1 = re.end.z;
			FloorZAt( d, p, re.from, re.start.x, re.start.y, z0 );
			FloorZAt( d, p, re.to, re.end.x, re.end.y, z1 );
			return z1 - z0;
		};
		for( size_t g = 0; g + 1 < groupFirst.size(); g++ )
		{
			size_t i = groupFirst[g];
			const size_t j = groupFirst[g + 1];
			const int32_t lo = groupPairs[g].first, hi = groupPairs[g].second;
			bool ab = false, ba = false;
			for( size_t k = i; k < j; k++ )
			{
				const Reach& re = d.reaches[cands[k].e];
				if( Usable( p, re.type, re.from, o.mask ) )
				{
					( re.from == lo ? ab : ba ) = true;
				}
			}
			const size_t gi = i;
			i = j;
			if( ab && ba )
			{
				continue;    // two-way: most pairs; no heights needed
			}
			double usableDz = 0, maxDz = -1;
			uint32_t usableE = cands[gi].e, maxE = cands[gi].e;
			for( size_t k = gi; k < j; k++ )
			{
				const Reach& re = d.reaches[cands[k].e];
				const double dz = std::fabs( reachDz( re ) );
				if( Usable( p, re.type, re.from, o.mask ) )
				{
					usableDz = dz;
					usableE = cands[k].e;
				}
				if( dz > maxDz )
				{
					maxDz = dz;
					maxE = cands[k].e;
				}
			}
			double dz = 0;
			uint32_t e = 0;
			if( ab || ba )
			{
				if( usableDz > barrier )
				{
					continue;
				}
				dz = usableDz;
				e = usableE;
			}
			else
			{
				if( !( maxDz <= barrier ) )
				{
					continue;    // no lower bound: at exactly maxStepHeight the compiler makes a barrier jump, not a walk
				}
				dz = maxDz;
				e = maxE;
			}
			const Reach& re = d.reaches[e];
			const size_t ulo = static_cast<size_t>( lo ), uhi = static_cast<size_t>( hi );
			const int32_t ca = comps.comp[ulo], cb = comps.comp[uhi];
			bool warn = false;
			double score = ( std::min )( p.floorU2[ulo], p.floorU2[uhi] );
			if( ca >= 0 && cb >= 0 && ca != cb )
			{
				const size_t smaller = compU2[static_cast<size_t>( ca )] <= compU2[static_cast<size_t>( cb )] ? static_cast<size_t>( ca ) : static_cast<size_t>( cb );
				warn = big( smaller );
				score = compU2[smaller];
			}
			// issue 8 (Fable finding 2): a usable reach one way only between floors within a step of each other is the
			// compiler's asymmetry on sloped terrain, not a step: its own kind, INFO
			if( ( ab || ba ) && dz <= step )
			{
				addLocal( K_ONEWAYWALK, LEVEL_INFO, score, lo, detail::Mid( re.start, re.end ), 0, hi, dz );
				continue;
			}
			addLocal( K_HIGHSTEP, warn ? LEVEL_WARN : LEVEL_INFO, score, lo, detail::Mid( re.start, re.end ), 0, hi, dz );
		}
	}
	AASVIS_STAGE( "analyze.highStep" );
	std::sort( localProblems.begin(), localProblems.end(), detail::ProblemLess );
	{
		// a candidate joins the earliest kept problem of its (kind, level, component pair) within mergeRadius (a WARN
		// highStep: the pair's first at any distance); kept problems are found through cells of mergeRadius (the 27
		// around the candidate), so a pair with thousands of candidates costs no square
		struct KeyState
		{
			std::unordered_map<uint64_t, std::vector<size_t>> cells;
			size_t first = SIZE_MAX;
		};
		std::map<std::array<int64_t, 4>, KeyState> kept;
		std::vector<Problem> merged;
		const double r2 = o.mergeRadius * o.mergeRadius;
		const double cellSize = o.mergeRadius > 0 ? o.mergeRadius : 1.0;
		auto cellOf = []( double v, double size ) { return static_cast<int64_t>( std::floor( v / size ) ); };
		auto pack = []( int64_t x, int64_t y, int64_t z ) {
			const int64_t off = int64_t( 1 ) << 20, mask = ( int64_t( 1 ) << 21 ) - 1;
			return ( static_cast<uint64_t>( ( x + off ) & mask ) << 42 ) | ( static_cast<uint64_t>( ( y + off ) & mask ) << 21 ) |
			       static_cast<uint64_t>( ( z + off ) & mask );
		};
		for( const Problem& pr : localProblems )
		{
			const int32_t ca = comps.comp[static_cast<size_t>( pr.area )];
			const int32_t cb = comps.comp[static_cast<size_t>( pr.other )];
			const std::array<int64_t, 4> key = { pr.kind, pr.level, ( std::min )( ca, cb ), ( std::max )( ca, cb ) };
			KeyState& ks = kept[key];
			size_t join = SIZE_MAX;
			if( pr.kind == K_HIGHSTEP && pr.level == LEVEL_WARN )
			{
				join = ks.first;
			}
			else
			{
				const int64_t cx = cellOf( pr.pos.x, cellSize ), cy = cellOf( pr.pos.y, cellSize ), cz = cellOf( pr.pos.z, cellSize );
				for( int64_t z = cz - 1; z <= cz + 1; z++ )
				{
					for( int64_t y = cy - 1; y <= cy + 1; y++ )
					{
						for( int64_t x = cx - 1; x <= cx + 1; x++ )
						{
							const auto it = ks.cells.find( pack( x, y, z ) );
							if( it == ks.cells.end() )
							{
								continue;
							}
							for( size_t idx : it->second )
							{
								const Problem& q = merged[idx];
								const double dx = static_cast<double>( q.pos.x ) - pr.pos.x, dy = static_cast<double>( q.pos.y ) - pr.pos.y,
								             dz = static_cast<double>( q.pos.z ) - pr.pos.z;
								if( idx < join && dx * dx + dy * dy + dz * dz <= r2 )
								{
									join = idx;
								}
							}
						}
					}
				}
			}
			if( join != SIZE_MAX )
			{
				merged[join].count++;
				continue;
			}
			const size_t idx = merged.size();
			merged.push_back( pr );
			if( ks.first == SIZE_MAX )
			{
				ks.first = idx;
			}
			ks.cells[pack( cellOf( pr.pos.x, cellSize ), cellOf( pr.pos.y, cellSize ), cellOf( pr.pos.z, cellSize ) )].push_back( idx );
		}
		for( const Problem& pr : merged )
		{
			if( pr.kind == K_SEAMGAP )
			{
				s.seamGaps++;
			}
			else if( pr.kind == K_ONEWAYWALK )
			{
				s.oneWayWalks++;
			}
			else
			{
				s.highSteps++;
			}
			probs.push_back( pr );
		}
	}
	AASVIS_STAGE( "analyze.merge" );
	// clusters over the routing cache budget (INFO)
	if( d.settings.cacheKB && d.clusters.size() > 1 )
	{
		std::vector<std::vector<int32_t>> members( d.clusters.size() );
		for( size_t a = 1; a < un; a++ )
		{
			const int32_t c = d.areas[a].cluster;
			if( c > 0 && static_cast<size_t>( c ) < d.clusters.size() )
			{
				members[static_cast<size_t>( c )].push_back( static_cast<int32_t>( a ) );
			}
		}
		for( size_t c = 1; c < d.clusters.size(); c++ )
		{
			const int64_t nra = d.clusters[c].numReachableAreas;
			const int64_t kb = nra * nra * 4 / 1024;
			if( kb > static_cast<int64_t>( d.settings.cacheKB ) && !members[c].empty() )
			{
				const int32_t rep = detail::RepArea( p, members[c].data(), members[c].size() );
				add( K_CLUSTERCACHE, LEVEL_INFO, static_cast<double>( kb ), rep, p.center[static_cast<size_t>( rep )],
				     static_cast<int64_t>( members[c].size() ), 0, static_cast<int64_t>( c ), static_cast<double>( kb ) );
			}
		}
	}
	// walk-off reaches a curtain removed (rbdmap; INFO)
	for( const Dropped& dr : d.dropped )
	{
		double z0 = dr.start.z, z1 = dr.end.z;
		FloorZAt( d, p, dr.from, dr.start.x, dr.start.y, z0 );
		FloorZAt( d, p, dr.to, dr.end.x, dr.end.y, z1 );
		const double dz = std::fabs( z1 - z0 );
		add( K_PORTALONESIDED, LEVEL_INFO, dz, dr.from, detail::Mid( dr.start, dr.end ), 0, 0, dr.to, dz );
	}
	// issue 8 (Fable finding 4): the producer's tree depth; over the game's limit the type is refused (rbdmap, AAS-merge A)
	s.treeDepth = d.treeDepth;
	if( d.treeDepth > AV_MAX_AAS_TREE_DEPTH )
	{
		const int32_t a = d.treeDepthArea > 0 && static_cast<size_t>( d.treeDepthArea ) < un ? d.treeDepthArea : 0;
		add( K_TREEDEPTH, LEVEL_ERROR, d.treeDepth, a, p.center[static_cast<size_t>( a )], 0, 0, AV_MAX_AAS_TREE_DEPTH, d.treeDepth );
	}
	for( const Problem& pr : probs )
	{
		if( pr.kind == K_OVERCAP )
		{
			s.overCap++;
		}
		else if( pr.kind == K_NEARCAP )
		{
			s.nearCap++;
		}
		else if( pr.kind == K_AIRLEAF )
		{
			s.airLeaves++;
		}
	}
	AASVIS_STAGE( "analyze.clustersDropped" );
	// issue 8: the levels are counted before the cut (the summary's kinds already were); the cap shares its rows by kind
	for( const Problem& pr : probs )
	{
		if( pr.level == LEVEL_ERROR )
		{
			s.errors++;
		}
		else if( pr.level == LEVEL_WARN )
		{
			s.warnings++;
		}
		else
		{
			s.infos++;
		}
	}
	std::sort( probs.begin(), probs.end(), detail::ProblemLess );
	if( probs.size() > o.maxProblems )
	{
		s.dropped = static_cast<int64_t>( probs.size() - o.maxProblems );
		detail::CapProblems( probs, o.maxProblems );
	}
	s.problems = static_cast<int64_t>( probs.size() );
	s.ramBytes = static_cast<int64_t>( EstimateRamBytes( static_cast<uint64_t>( s.areas ) ) );
	r.problems.swap( probs );
}
// Normalize + Prepare + Analyze
inline bool Analyze( Data& d, const Options& o, Result& r, std::string* err )
{
	if( !Normalize( d, err ) )
	{
		return false;
	}
	Prepared p;
	if( !Prepare( d, p, err ) )
	{
		return false;
	}
	Analyze( d, p, o, r );
	return true;
}

// ------------------------------------------------------------------------------------------------------------------
// The overlay "aasvis 2": write
// ------------------------------------------------------------------------------------------------------------------
namespace detail
{
template <class Sink>
struct Out
{
	Sink& sink;
	std::string buf;
	int64_t lines = 0;
	explicit Out( Sink& s ) : sink( s )
	{
		buf.reserve( 1 << 16 );
	}
	void Flush()
	{
		if( !buf.empty() )
		{
			sink( buf.data(), buf.size() );
			buf.clear();
		}
	}
	void S( const char* s )
	{
		buf += s;
	}
	void S( const std::string& s )
	{
		buf += s;
	}
	void I( int64_t v )
	{
		char t[32];
		const std::to_chars_result r = std::to_chars( t, t + sizeof( t ), v );
		buf.append( t, static_cast<size_t>( r.ptr - t ) );
	}
	void Fv( float v )
	{
		char t[48];
		const std::to_chars_result r = std::to_chars( t, t + sizeof( t ), Canon( v ), std::chars_format::general, 9 );
		buf.append( t, static_cast<size_t>( r.ptr - t ) );
	}
	void D( double v )
	{
		char t[48];
		const std::to_chars_result r = std::to_chars( t, t + sizeof( t ), v == 0.0 ? 0.0 : v, std::chars_format::general, 9 );
		buf.append( t, static_cast<size_t>( r.ptr - t ) );
	}
	void Sp()
	{
		buf += ' ';
	}
	void Nl()
	{
		buf += '\n';
		lines++;
		if( buf.size() >= ( 1 << 16 ) )
		{
			Flush();
		}
	}
};
} // namespace detail

// Precondition: d and r come from one Normalize + Prepare + Analyze (or one ReadOverlay): r.areas has d.areas' size and
// every index in d is in range (Normalize and Prepare refuse anything else).
template <class Sink>
void WriteOverlay( const Data& d, const Result& r, Sink&& sink )
{
	AASVIS_ASSERT( r.areas.size() == d.areas.size() );
	detail::Out<Sink> o( sink );
	o.S( "aasvis " );
	o.I( FORMAT_VERSION );
	o.Nl();
	o.S( "map " );
	o.S( d.map );
	o.S( " type " );
	o.S( d.type );
	o.S( " crc " );
	o.I( d.crc );
	o.S( d.refused ? " state refused" : " state written" );
	if( d.aasBytes >= 0 )
	{
		o.S( " aasBytes " );
		o.I( d.aasBytes );
	}
	o.Nl();
	const Settings& st = d.settings;
	o.S( "settings box" );
	for( int k = 0; k < 3; k++ )
	{
		o.Sp();
		o.Fv( st.boxMin[k] );
	}
	for( int k = 0; k < 3; k++ )
	{
		o.Sp();
		o.Fv( st.boxMax[k] );
	}
	o.S( " step " );
	o.Fv( st.step );
	o.S( " barrier " );
	o.Fv( st.barrier );
	o.S( " fall " );
	o.Fv( st.fall );
	o.S( " reachCap " );
	o.I( st.reachCap );
	o.S( " trigger " );
	o.I( st.airTrigger );
	o.S( " cacheKB " );
	o.I( st.cacheKB );
	o.Nl();
	size_t nk = 0;
	const SummaryKey* keys = SummaryKeys( nk );
	o.S( "summary" );
	for( size_t i = 0; i < nk; i++ )
	{
		o.Sp();
		o.S( keys[i].name );
		o.Sp();
		o.I( r.summary.*( keys[i].field ) );
	}
	o.Nl();
	o.S( "vertices " );
	o.I( static_cast<int64_t>( d.vertices.size() ) );
	o.Nl();
	for( const Vec3& v : d.vertices )
	{
		o.Fv( v.x );
		o.Sp();
		o.Fv( v.y );
		o.Sp();
		o.Fv( v.z );
		o.Nl();
	}
	o.S( "areas " );
	o.I( static_cast<int64_t>( d.areas.size() ) );
	o.Nl();
	for( size_t a = 0; a < d.areas.size(); a++ )
	{
		const AreaIn& ai = d.areas[a];
		const AreaOut& ao = r.areas[a];
		o.I( ai.flags );
		o.Sp();
		o.I( ai.contents );
		o.Sp();
		o.I( ai.cluster );
		o.Sp();
		o.I( ao.out );
		o.Sp();
		o.I( ao.in );
		o.Sp();
		o.I( ao.fly );
		o.Sp();
		o.I( ao.comp );
		o.Sp();
		o.I( ao.compAll );
		o.Sp();
		o.I( ao.cls );
		o.Sp();
		o.I( ao.clsAll );
		o.Sp();
		o.I( ao.layer );
		o.Sp();
		o.I( ao.split );
		o.Nl();
	}
	o.S( "floors " );
	o.I( static_cast<int64_t>( d.floors.size() ) );
	o.Nl();
	for( const Floor& f : d.floors )
	{
		o.I( f.area );
		o.Sp();
		o.I( f.count );
		for( uint32_t i = 0; i < f.count; i++ )
		{
			o.Sp();
			o.I( d.floorVerts[f.first + i] );
		}
		o.Nl();
	}
	o.S( "boxes " );
	o.I( static_cast<int64_t>( d.boxes.size() ) );
	o.Nl();
	for( const Box& b : d.boxes )
	{
		o.I( b.area );
		for( int k = 0; k < 3; k++ )
		{
			o.Sp();
			o.Fv( b.mins[k] );
		}
		for( int k = 0; k < 3; k++ )
		{
			o.Sp();
			o.Fv( b.maxs[k] );
		}
		o.Nl();
	}
	int64_t nr = 0;
	for( const Reach& re : d.reaches )
	{
		nr += ( re.type & AV_TFL_FLY ) ? 0 : 1;
	}
	o.S( "reaches " );
	o.I( nr );
	o.Nl();
	for( const Reach& re : d.reaches )
	{
		if( re.type & AV_TFL_FLY )
		{
			continue;
		}
		o.I( re.from );
		o.Sp();
		o.I( re.to );
		o.Sp();
		o.I( re.type );
		if( re.type != AV_TFL_WALK )
		{
			o.Sp();
			o.Fv( re.start.x );
			o.Sp();
			o.Fv( re.start.y );
			o.Sp();
			o.Fv( re.start.z );
			o.Sp();
			o.Fv( re.end.x );
			o.Sp();
			o.Fv( re.end.y );
			o.Sp();
			o.Fv( re.end.z );
		}
		o.Nl();
	}
	o.S( "seeds " );
	o.I( static_cast<int64_t>( d.seeds.size() ) );
	o.Nl();
	for( size_t i = 0; i < d.seeds.size(); i++ )
	{
		const Seed& sd = d.seeds[i];
		o.I( sd.kind );
		o.Sp();
		o.S( sd.cls );
		o.Sp();
		o.Fv( sd.pos.x );
		o.Sp();
		o.Fv( sd.pos.y );
		o.Sp();
		o.Fv( sd.pos.z );
		o.Sp();
		o.I( sd.area );
		o.Nl();
	}
	o.S( "problems " );
	o.I( static_cast<int64_t>( r.problems.size() ) );
	o.Nl();
	for( const Problem& pr : r.problems )
	{
		o.S( KindName( pr.kind ) );
		o.Sp();
		o.I( pr.level );
		o.Sp();
		o.D( pr.score );
		o.Sp();
		o.I( pr.area );
		o.Sp();
		o.Fv( pr.pos.x );
		o.Sp();
		o.Fv( pr.pos.y );
		o.Sp();
		o.Fv( pr.pos.z );
		o.Sp();
		o.I( pr.count );
		o.Sp();
		o.D( pr.floor );
		o.Sp();
		o.I( pr.other );
		o.Sp();
		o.D( pr.value );
		o.Nl();
	}
	// issue 11: the cut sources; "edgecuts" counts the floors, or 0 when the producer has none (the game, the tool)
	AASVIS_ASSERT( d.floorCuts.empty() || d.floorCuts.size() == d.floorVerts.size() );
	o.S( "prims " );
	o.I( static_cast<int64_t>( d.prims.size() ) );
	o.Nl();
	for( const Prim& pm : d.prims )
	{
		o.S( PrimTypeName( pm.type ) );
		o.Sp();
		o.I( pm.entity );
		o.Sp();
		o.I( pm.brush );
		o.Sp();
		o.I( pm.sides );
		for( int k = 0; k < 3; k++ )
		{
			o.Sp();
			o.Fv( pm.mins[k] );
		}
		for( int k = 0; k < 3; k++ )
		{
			o.Sp();
			o.Fv( pm.maxs[k] );
		}
		for( int k = 0; k < 3; k++ )    // issue 12
		{
			o.Sp();
			o.Fv( pm.centroid[k] );
		}
		o.Nl();
	}
	o.S( "cuts " );
	o.I( static_cast<int64_t>( d.cuts.size() ) );
	o.Nl();
	for( const Cut& cu : d.cuts )
	{
		o.S( CutKindName( cu.kind ) );
		o.Sp();
		o.I( cu.flags );
		o.Sp();
		o.I( cu.prim );
		o.Sp();
		o.I( cu.side );
		for( int k = 0; k < 3; k++ )
		{
			o.Sp();
			o.Fv( cu.normal[k] );
		}
		o.Sp();
		o.Fv( cu.dist );
		o.Nl();
	}
	o.S( "edgecuts " );
	o.I( d.floorCuts.empty() ? 0 : static_cast<int64_t>( d.floors.size() ) );
	o.Nl();
	if( !d.floorCuts.empty() )
	{
		for( const Floor& f : d.floors )
		{
			for( uint32_t i = 0; i < f.count; i++ )
			{
				if( i )
				{
					o.Sp();
				}
				o.I( d.floorCuts[f.first + i] );
			}
			o.Nl();
		}
	}
	const int64_t lines = o.lines;
	o.S( "end " );
	o.I( lines );
	o.Nl();
	o.Flush();
}
inline void WriteOverlay( const Data& d, const Result& r, std::string& out )
{
	out.clear();
	WriteOverlay( d, r, [&out]( const char* s, size_t n ) { out.append( s, n ); } );
}
// The overlay's seeds line carries the core's floor area: producers call this after Analyze so Data::seeds[i].area
// holds it (WriteOverlay writes Data::seeds).
inline void SetSeedAreas( Data& d, const Prepared& p )
{
	for( size_t i = 0; i < d.seeds.size() && i < p.seedArea.size(); i++ )
	{
		d.seeds[i].area = p.seedArea[i];
	}
}
// Normalize + Prepare + Analyze + SetSeedAreas + WriteOverlay
inline bool AnalyzeAndWrite( Data& d, const Options& o, Result& r, std::string& out, std::string* err )
{
	if( !Normalize( d, err ) )
	{
		return false;
	}
	Prepared p;
	if( !Prepare( d, p, err ) )
	{
		return false;
	}
	Analyze( d, p, o, r );
	SetSeedAreas( d, p );
	WriteOverlay( d, r, out );
	return true;
}

// ------------------------------------------------------------------------------------------------------------------
// The overlay: read
// ------------------------------------------------------------------------------------------------------------------
struct Overlay
{
	Data data;
	Result result;
};
namespace detail
{
struct Cursor
{
	const char* p = nullptr;
	const char* end = nullptr;
	int64_t line = 1;
	std::string error;
	bool Fail( const std::string& why )
	{
		if( error.empty() )
		{
			error = "line " + std::to_string( line ) + ": " + why;
		}
		return false;
	}
	bool Token( const char*& s, size_t& n )
	{
		while( p < end && *p == ' ' )
		{
			p++;
		}
		s = p;
		while( p < end && *p != ' ' && *p != '\n' && *p != '\r' )
		{
			p++;
		}
		n = static_cast<size_t>( p - s );
		return n > 0 || Fail( p >= end ? "file ends early (incomplete)" : "missing value" );
	}
	bool Word( std::string& w )
	{
		const char* s = nullptr;
		size_t n = 0;
		if( !Token( s, n ) )
		{
			return false;
		}
		w.assign( s, n );
		return true;
	}
	bool Expect( const char* w )
	{
		const char* s = nullptr;
		size_t n = 0;
		if( !Token( s, n ) )
		{
			return false;
		}
		size_t k = 0;
		while( w[k] && k < n && w[k] == s[k] )
		{
			k++;
		}
		return ( w[k] == 0 && k == n ) || Fail( std::string( "expected " ) + w );
	}
	bool Int( int64_t& v, int64_t lo, int64_t hi )
	{
		const char* s = nullptr;
		size_t n = 0;
		if( !Token( s, n ) )
		{
			return false;
		}
		const std::from_chars_result r = std::from_chars( s, s + n, v );
		if( r.ec != std::errc() || r.ptr != s + n )
		{
			return Fail( "bad integer" );
		}
		return ( v >= lo && v <= hi ) || Fail( "integer out of range" );
	}
	template <class T>
	bool Get( T& out, int64_t lo, int64_t hi )
	{
		int64_t v = 0;
		if( !Int( v, lo, hi ) )
		{
			return false;
		}
		out = static_cast<T>( v );
		return true;
	}
	bool Flt( float& v )
	{
		const char* s = nullptr;
		size_t n = 0;
		if( !Token( s, n ) )
		{
			return false;
		}
		const std::from_chars_result r = std::from_chars( s, s + n, v );
		// finite only: the writer never writes nan or inf, and a damaged one would reach the sorts and the grid
		return ( r.ec == std::errc() && r.ptr == s + n && std::isfinite( v ) ) || Fail( "bad number" );
	}
	bool Dbl( double& v )
	{
		const char* s = nullptr;
		size_t n = 0;
		if( !Token( s, n ) )
		{
			return false;
		}
		const std::from_chars_result r = std::from_chars( s, s + n, v );
		// finite only: the writer never writes nan or inf, and a damaged one would reach the sorts and the grid
		return ( r.ec == std::errc() && r.ptr == s + n && std::isfinite( v ) ) || Fail( "bad number" );
	}
	bool Vec( Vec3& v )
	{
		return Flt( v.x ) && Flt( v.y ) && Flt( v.z );
	}
	bool Eol()
	{
		while( p < end && *p == ' ' )
		{
			p++;
		}
		if( p < end && *p == '\r' )
		{
			return Fail( "carriage return (the overlay is LF only)" );
		}
		if( p >= end || *p != '\n' )
		{
			return Fail( p >= end ? "file ends inside a line (incomplete)" : "trailing data on the line" );
		}
		p++;
		line++;
		return true;
	}
	bool Section( const char* name, size_t& n, size_t bytesLeft )
	{
		int64_t v = 0;
		if( !Expect( name ) || !Int( v, 0, INT32_MAX ) || !Eol() )
		{
			return false;
		}
		// a line holds at least two bytes: a count past that is a damaged file, not an allocation
		if( static_cast<uint64_t>( v ) > bytesLeft / 2 + 1 )
		{
			return Fail( std::string( name ) + " count exceeds the file" );
		}
		n = static_cast<size_t>( v );
		return true;
	}
	size_t Left() const
	{
		return static_cast<size_t>( end - p );
	}
};
} // namespace detail

constexpr int64_t I32MIN = INT32_MIN, I32MAX = INT32_MAX, U32MAX = UINT32_MAX;
namespace detail
{
// the first four lines: "aasvis <version>", map / type / crc / state, settings, summary
inline bool ReadHeader( Cursor& c, Data& d, Summary& sum, std::string* err )
{
	auto fail = [&]() { return detail::Err( err, c.error.empty() ? std::string( "bad overlay" ) : c.error ); };
	int64_t version = 0;
	if( !c.Expect( "aasvis" ) || !c.Int( version, 0, INT32_MAX ) || !c.Eol() )
	{
		return fail();
	}
	// issue 11: 1 (no cut sources) and 2; issue 10 and older readers refuse a 2 here with this message
	if( version < FORMAT_VERSION_MIN || version > FORMAT_VERSION )
	{
		return detail::Err( err, "overlay version " + std::to_string( version ) + ", this reader knows " + std::to_string( FORMAT_VERSION_MIN ) + " to " + std::to_string( FORMAT_VERSION ) );
	}
	d.version = static_cast<int32_t>( version );
	std::string state;
	if( !c.Expect( "map" ) || !c.Word( d.map ) || !c.Expect( "type" ) || !c.Word( d.type ) || !c.Expect( "crc" ) ||
	    !c.Get( d.crc, 0, U32MAX ) || !c.Expect( "state" ) || !c.Word( state ) )
	{
		return fail();
	}
	// issue 5: an optional "aasBytes <n>" after the state; an overlay without it reads as unknown (-1)
	d.aasBytes = -1;
	while( c.p < c.end && *c.p == ' ' )
	{
		c.p++;
	}
	if( c.p < c.end && *c.p != '\n' && *c.p != '\r' && ( !c.Expect( "aasBytes" ) || !c.Int( d.aasBytes, 0, INT64_MAX ) ) )
	{
		return fail();
	}
	if( !c.Eol() )
	{
		return fail();
	}
	if( state != "written" && state != "refused" )
	{
		return detail::Err( err, "unknown state " + state );
	}
	d.refused = state == "refused";
	Settings& st = d.settings;
	if( !c.Expect( "settings" ) || !c.Expect( "box" ) || !c.Flt( st.boxMin[0] ) || !c.Flt( st.boxMin[1] ) || !c.Flt( st.boxMin[2] ) ||
	    !c.Flt( st.boxMax[0] ) || !c.Flt( st.boxMax[1] ) || !c.Flt( st.boxMax[2] ) || !c.Expect( "step" ) || !c.Flt( st.step ) ||
	    !c.Expect( "barrier" ) || !c.Flt( st.barrier ) || !c.Expect( "fall" ) || !c.Flt( st.fall ) || !c.Expect( "reachCap" ) ||
	    !c.Get( st.reachCap, 0, U32MAX ) || !c.Expect( "trigger" ) || !c.Get( st.airTrigger, 0, U32MAX ) ||
	    !c.Expect( "cacheKB" ) || !c.Get( st.cacheKB, 0, U32MAX ) || !c.Eol() )
	{
		return fail();
	}
	size_t nk = 0;
	const SummaryKey* keys = SummaryKeys( nk );
	if( !c.Expect( "summary" ) )
	{
		return fail();
	}
	for( size_t i = 0; i < nk; i++ )
	{
		// issue 8: an overlay written before issue 8 ends the line after its 38 keys; the later ones read as 0
		while( i >= SUMMARY_KEYS_ISSUE7 && c.p < c.end && *c.p == ' ' )
		{
			c.p++;
		}
		if( i >= SUMMARY_KEYS_ISSUE7 && c.p < c.end && *c.p == '\n' )
		{
			break;
		}
		if( !c.Expect( keys[i].name ) || !c.Int( sum.*( keys[i].field ), 0, INT64_MAX ) )
		{
			return fail();
		}
	}
	if( !c.Eol() )
	{
		return fail();
	}
	return true;
}
inline bool ReadOverlayBody( const char* text, size_t size, Overlay& ov, std::string* err )
{
	ov = Overlay();
	Data& d = ov.data;
	Result& r = ov.result;
	detail::Cursor c;
	c.p = text;
	c.end = text + size;
	auto fail = [&]() { return detail::Err( err, c.error.empty() ? std::string( "bad overlay" ) : c.error ); };
	if( !detail::ReadHeader( c, d, r.summary, err ) )
	{
		return false;
	}
	size_t n = 0;
	if( !c.Section( "vertices", n, c.Left() ) )
	{
		return fail();
	}
	d.vertices.resize( n );
	for( Vec3& v : d.vertices )
	{
		if( !c.Vec( v ) || !c.Eol() )
		{
			return fail();
		}
	}
	if( !c.Section( "areas", n, c.Left() ) )
	{
		return fail();
	}
	if( n == 0 )
	{
		return detail::Err( err, "no areas" );
	}
	d.areas.resize( n );
	r.areas.resize( n );
	for( size_t a = 0; a < n; a++ )
	{
		AreaIn& ai = d.areas[a];
		AreaOut& ao = r.areas[a];
		if( !c.Get( ai.flags, 0, 65535 ) || !c.Get( ai.contents, 0, 65535 ) || !c.Get( ai.cluster, I32MIN, I32MAX ) ||
		    !c.Get( ao.out, 0, U32MAX ) || !c.Get( ao.in, 0, U32MAX ) || !c.Get( ao.fly, 0, U32MAX ) ||
		    !c.Get( ao.comp, -1, I32MAX ) || !c.Get( ao.compAll, -1, I32MAX ) || !c.Get( ao.cls, -1, 3 ) ||
		    !c.Get( ao.clsAll, -1, 3 ) || !c.Get( ao.layer, 0, 65535 ) || !c.Get( ao.split, I32MIN, I32MAX ) || !c.Eol() )
		{
			return fail();
		}
		ai.flyOut = ao.fly;
	}
	const int64_t na = static_cast<int64_t>( n );
	if( !c.Section( "floors", n, c.Left() ) )
	{
		return fail();
	}
	d.floors.resize( n );
	for( Floor& f : d.floors )
	{
		if( !c.Get( f.area, 1, na - 1 ) || !c.Get( f.count, 0, ( std::min )( static_cast<int64_t>( c.Left() ), U32MAX ) ) )
		{
			return fail();
		}
		// issue 7: Floor::first is 32 bits; a file past that is refused, never wrapped
		if( static_cast<uint64_t>( d.floorVerts.size() ) + f.count > MAX_FLOOR_VERTS )
		{
			c.Fail( "floor vertices pass 2^32" );
			return fail();
		}
		f.first = static_cast<uint32_t>( d.floorVerts.size() );
		for( uint32_t i = 0; i < f.count; i++ )
		{
			uint32_t v = 0;
			if( !c.Get( v, 0, static_cast<int64_t>( d.vertices.size() ) - 1 ) )
			{
				return fail();
			}
			d.floorVerts.push_back( v );
		}
		if( !c.Eol() )
		{
			return fail();
		}
	}
	if( !c.Section( "boxes", n, c.Left() ) )
	{
		return fail();
	}
	d.boxes.resize( n );
	for( Box& b : d.boxes )
	{
		if( !c.Get( b.area, 1, na - 1 ) || !c.Flt( b.mins[0] ) || !c.Flt( b.mins[1] ) || !c.Flt( b.mins[2] ) || !c.Flt( b.maxs[0] ) ||
		    !c.Flt( b.maxs[1] ) || !c.Flt( b.maxs[2] ) || !c.Eol() )
		{
			return fail();
		}
	}
	if( !c.Section( "reaches", n, c.Left() ) )
	{
		return fail();
	}
	d.reaches.resize( n );
	std::vector<uint32_t> inListed( d.areas.size(), 0 ), outListed( d.areas.size(), 0 );
	for( Reach& re : d.reaches )
	{
		if( !c.Get( re.from, 1, na - 1 ) || !c.Get( re.to, 1, na - 1 ) || !c.Get( re.type, 0, U32MAX ) )
		{
			return fail();
		}
		if( re.type != AV_TFL_WALK && ( !c.Vec( re.start ) || !c.Vec( re.end ) ) )
		{
			return fail();
		}
		if( !c.Eol() )
		{
			return fail();
		}
		inListed[static_cast<size_t>( re.to )]++;
		outListed[static_cast<size_t>( re.from )]++;
	}
	for( size_t a = 0; a < d.areas.size(); a++ )
	{
		// in = fly reaches in + listed reaches in; out = fly + listed reaches out (the writer lists every non-fly reach)
		if( r.areas[a].in < inListed[a] || static_cast<uint64_t>( r.areas[a].out ) != static_cast<uint64_t>( r.areas[a].fly ) + outListed[a] )
		{
			return detail::Err( err, "area " + std::to_string( a ) + ": its in / out / fly counts do not match its listed reaches" );
		}
		d.areas[a].flyIn = r.areas[a].in - inListed[a];
	}
	if( !c.Section( "seeds", n, c.Left() ) )
	{
		return fail();
	}
	d.seeds.resize( n );
	for( Seed& sd : d.seeds )
	{
		if( !c.Get( sd.kind, 0, 255 ) || !c.Word( sd.cls ) || !c.Vec( sd.pos ) || !c.Get( sd.area, 0, na - 1 ) || !c.Eol() )
		{
			return fail();
		}
	}
	if( !c.Section( "problems", n, c.Left() ) )
	{
		return fail();
	}
	r.problems.resize( n );
	for( Problem& pr : r.problems )
	{
		std::string kind;
		if( !c.Word( kind ) )
		{
			return fail();
		}
		const int k = KindFromName( kind );
		if( k < 0 )
		{
			c.Fail( "unknown problem kind " + kind );
			return fail();
		}
		pr.kind = static_cast<uint8_t>( k );
		if( !c.Get( pr.level, 0, 2 ) || !c.Dbl( pr.score ) || !c.Get( pr.area, 0, na - 1 ) || !c.Vec( pr.pos ) ||
		    !c.Get( pr.count, INT64_MIN, INT64_MAX ) || !c.Dbl( pr.floor ) || !c.Get( pr.other, INT64_MIN, INT64_MAX ) ||
		    !c.Dbl( pr.value ) || !c.Eol() )
		{
			return fail();
		}
	}
	// issue 11: the cut sources of a version 2 overlay (a version 1 one has none: the tables stay empty)
	if( d.version >= 2 )
	{
		if( !c.Section( "prims", n, c.Left() ) )
		{
			return fail();
		}
		d.prims.resize( n );
		for( Prim& pm : d.prims )
		{
			std::string type;
			if( !c.Word( type ) )
			{
				return fail();
			}
			const int t = PrimTypeFromName( type );
			if( t < 0 )
			{
				c.Fail( "unknown primitive type " + type );
				return fail();
			}
			pm.type = static_cast<uint8_t>( t );
			if( !c.Get( pm.entity, -1, I32MAX ) || !c.Get( pm.brush, -1, I32MAX ) || !c.Get( pm.sides, 0, I32MAX ) || !c.Flt( pm.mins[0] ) ||
			    !c.Flt( pm.mins[1] ) || !c.Flt( pm.mins[2] ) || !c.Flt( pm.maxs[0] ) || !c.Flt( pm.maxs[1] ) || !c.Flt( pm.maxs[2] ) ||
			    !c.Flt( pm.centroid[0] ) || !c.Flt( pm.centroid[1] ) || !c.Flt( pm.centroid[2] ) || !c.Eol() )    // issue 12: centroid
			{
				return fail();
			}
		}
		const int64_t np = static_cast<int64_t>( n );
		if( !c.Section( "cuts", n, c.Left() ) )
		{
			return fail();
		}
		d.cuts.resize( n );
		for( Cut& cu : d.cuts )
		{
			std::string kind;
			if( !c.Word( kind ) )
			{
				return fail();
			}
			const int k = CutKindFromName( kind );
			if( k < 0 )
			{
				c.Fail( "unknown cut kind " + kind );
				return fail();
			}
			cu.kind = static_cast<uint8_t>( k );
			if( !c.Get( cu.flags, 0, CUT_FLAG_MASK ) || !c.Get( cu.prim, -1, np - 1 ) || !c.Get( cu.side, -1, I32MAX ) || !c.Flt( cu.normal[0] ) ||
			    !c.Flt( cu.normal[1] ) || !c.Flt( cu.normal[2] ) || !c.Flt( cu.dist ) || !c.Eol() )
			{
				return fail();
			}
		}
		const int64_t nc = static_cast<int64_t>( n );
		if( !c.Section( "edgecuts", n, c.Left() ) )
		{
			return fail();
		}
		if( n != 0 && n != d.floors.size() )
		{
			c.Fail( "edgecuts counts " + std::to_string( n ) + " floors, the overlay has " + std::to_string( d.floors.size() ) );
			return fail();
		}
		if( n != 0 )
		{
			d.floorCuts.reserve( d.floorVerts.size() );
			for( const Floor& f : d.floors )
			{
				for( uint32_t i = 0; i < f.count; i++ )
				{
					uint32_t ci = 0;
					if( !c.Get( ci, 0, nc - 1 ) )
					{
						return fail();
					}
					d.floorCuts.push_back( ci );
				}
				if( !c.Eol() )
				{
					return fail();
				}
			}
		}
	}
	int64_t lines = 0;
	if( !c.Expect( "end" ) || !c.Int( lines, 0, INT64_MAX ) || !c.Eol() )
	{
		return fail();
	}
	if( lines != c.line - 2 )
	{
		return detail::Err( err, "end line counts " + std::to_string( lines ) + " lines, the file has " + std::to_string( c.line - 2 ) );
	}
	if( c.p != c.end )
	{
		return detail::Err( err, "data after the end line" );
	}
	// geometry again (the same code as the producer's)
	Prepared p;
	std::string why;
	if( !Prepare( d, p, &why ) )
	{
		return detail::Err( err, "overlay data: " + why );
	}
	for( size_t a = 0; a < d.areas.size(); a++ )
	{
		AreaOut& ao = r.areas[a];
		ao.floor = p.floorU2[a];
		ao.c = p.center[a];
		ao.zmin = p.zmin[a];
		ao.zmax = p.zmax[a];
	}
	r.mask = AV_MASK_WALKER;
	return true;
}
} // namespace detail
// Reads "aasvis 2", and "aasvis 1" (issue 10 and older: Data::version 1, no cut sources). The file must end with its
// "end" line: a file without it is incomplete (a watcher waits and reads again). The per-area geometry (floor,
// centroid, z range) and the layer grid are computed again from the floors. On false the Overlay is left empty (as
// default-constructed), never half filled.
inline bool ReadOverlay( const char* text, size_t size, Overlay& ov, std::string* err )
{
	if( !detail::ReadOverlayBody( text, size, ov, err ) )
	{
		ov = Overlay();
		return false;
	}
	return true;
}
// a whole-file check for a watcher: the last line is "end " and its number (digits only), LF-terminated
inline bool OverlayLooksComplete( const char* text, size_t size )
{
	if( size < 6 || text[size - 1] != '\n' )
	{
		return false;
	}
	size_t i = size - 1;
	while( i > 0 && text[i - 1] != '\n' )
	{
		i--;
	}
	if( !( size - i > 5 && text[i] == 'e' && text[i + 1] == 'n' && text[i + 2] == 'd' && text[i + 3] == ' ' ) )
	{
		return false;
	}
	for( size_t k = i + 4; k + 1 < size; k++ )
	{
		if( text[k] < '0' || text[k] > '9' )
		{
			return false;
		}
	}
	return true;
}
// The header of an overlay without its sections: a cheap look for a type list, the post-bake counter or a watcher.
struct OverlayHeader
{
	int32_t version = FORMAT_VERSION;
	std::string map, type;
	uint32_t crc = 0;
	bool refused = false;
	int64_t aasBytes = -1;    // the .aas file's byte size the overlay was written beside; -1 = unknown (see Data)
	Settings settings;
	Summary summary;
	bool complete = false;    // the last line is "end <n>" and n counts the lines above it (the file is whole)
	int64_t lines = 0;        // the lines of the file, the end line included
};
// Reads the four header lines (version, map / type / crc / state, settings, summary) and checks the end line by
// counting the file's lines; the sections are not parsed. Returns false on another version or a damaged header (err
// says which); a file still being written reads true with complete = false.
inline bool ReadOverlayHeader( const char* text, size_t size, OverlayHeader& h, std::string* err )
{
	h = OverlayHeader();
	detail::Cursor c;
	c.p = text;
	c.end = text + size;
	Data d;
	if( !detail::ReadHeader( c, d, h.summary, err ) )
	{
		h = OverlayHeader();    // never half filled
		return false;
	}
	h.version = d.version;    // issue 11
	h.map = d.map;
	h.type = d.type;
	h.crc = d.crc;
	h.refused = d.refused;
	h.aasBytes = d.aasBytes;
	h.settings = d.settings;
	int64_t lines = 0;
	for( size_t i = 0; i < size; i++ )
	{
		lines += text[i] == '\n' ? 1 : 0;
	}
	h.lines = lines;
	if( OverlayLooksComplete( text, size ) )
	{
		size_t i = size - 1;
		while( i > 0 && text[i - 1] != '\n' )
		{
			i--;
		}
		int64_t n = -1;
		const std::from_chars_result r = std::from_chars( text + i + 4, text + size - 1, n );
		h.complete = r.ec == std::errc() && r.ptr == text + size - 1 && n == lines - 1;
	}
	return true;
}

// issue 11: the source of floor f's edge k (from vertex k to k + 1, the last back to the first); nullptr when the data
// has no cut sources (a version 1 overlay, the game, the tool) or f / k is out of range
inline const Cut* FloorEdgeCut( const Data& d, size_t f, uint32_t k )
{
	if( d.floorCuts.empty() || f >= d.floors.size() || k >= d.floors[f].count )
	{
		return nullptr;
	}
	const size_t at = static_cast<size_t>( d.floors[f].first ) + k;
	return ( at < d.floorCuts.size() && d.floorCuts[at] < d.cuts.size() ) ? &d.cuts[d.floorCuts[at]] : nullptr;
}
// the primitive a cut names; nullptr for none (prim -1) or out of range
inline const Prim* CutPrim( const Data& d, const Cut& c )
{
	return ( c.prim >= 0 && static_cast<size_t>( c.prim ) < d.prims.size() ) ? &d.prims[static_cast<size_t>( c.prim )] : nullptr;
}
// the floor edges of each kind (all zero without cut sources)
inline std::array<uint64_t, CUT_COUNT> CutKindCounts( const Data& d )
{
	std::array<uint64_t, CUT_COUNT> counts{};
	for( uint32_t ci : d.floorCuts )
	{
		if( ci < d.cuts.size() && d.cuts[ci].kind < CUT_COUNT )
		{
			counts[d.cuts[ci].kind]++;
		}
	}
	return counts;
}

// ------------------------------------------------------------------------------------------------------------------
// CSV (the tool's dump and the game's aasVis dump: one column set)
// ------------------------------------------------------------------------------------------------------------------
template <class Sink>
void WriteAreasCsv( const Data& d, const Result& r, Sink&& sink )
{
	detail::Out<Sink> o( sink );
	o.S( "area,flags,contents,cluster,out,in,fly,comp,compAll,cls,clsAll,layer,split,floor,cx,cy,cz,zmin,zmax" );
	o.Nl();
	for( size_t a = 1; a < d.areas.size() && a < r.areas.size(); a++ )
	{
		const AreaIn& ai = d.areas[a];
		const AreaOut& ao = r.areas[a];
		const int64_t ints[] = { static_cast<int64_t>( a ), ai.flags, ai.contents, ai.cluster, ao.out, ao.in, ao.fly, ao.comp,
			ao.compAll, ao.cls, ao.clsAll, ao.layer, ao.split };
		for( size_t i = 0; i < sizeof( ints ) / sizeof( ints[0] ); i++ )
		{
			if( i )
			{
				o.S( "," );
			}
			o.I( ints[i] );
		}
		o.S( "," );
		o.D( ao.floor );
		const float fl[] = { ao.c.x, ao.c.y, ao.c.z, ao.zmin, ao.zmax };
		for( float f : fl )
		{
			o.S( "," );
			o.Fv( f );
		}
		o.Nl();
	}
	o.Flush();
}
template <class Sink>
void WriteProblemsCsv( const Result& r, Sink&& sink )
{
	detail::Out<Sink> o( sink );
	o.S( "rank,kind,level,score,area,x,y,z,count,floor,other,value" );
	o.Nl();
	for( size_t i = 0; i < r.problems.size(); i++ )
	{
		const Problem& pr = r.problems[i];
		o.I( static_cast<int64_t>( i + 1 ) );
		o.S( "," );
		o.S( KindName( pr.kind ) );
		o.S( "," );
		o.I( pr.level );
		o.S( "," );
		o.D( pr.score );
		o.S( "," );
		o.I( pr.area );
		o.S( "," );
		o.Fv( pr.pos.x );
		o.S( "," );
		o.Fv( pr.pos.y );
		o.S( "," );
		o.Fv( pr.pos.z );
		o.S( "," );
		o.I( pr.count );
		o.S( "," );
		o.D( pr.floor );
		o.S( "," );
		o.I( pr.other );
		o.S( "," );
		o.D( pr.value );
		o.Nl();
	}
	o.Flush();
}

// ------------------------------------------------------------------------------------------------------------------
// The post-bake counter: AAS areas per type and the estimated RAM against the 16 GB budget
// ------------------------------------------------------------------------------------------------------------------
// EstimateRamBytes (above): areas x 3,428,790,272 / 1,977,911 = about 1,733.5 B an area. R5.5's AAS increment of the
// om64k hull, private bytes with AAS minus without (plans/single-map/R5-measurement/R54-R55.md), over the six types'
// areas at E = 64 (329,896 aas48, 330,415 aas96, 328,818 guardian, 329,856 mancubus, 329,147 sabaoth, 329,779
// cyberdemon: plans/map-graph/gates-2b/sm/r5/RESULTS-R5.md section 3). Commit, not residency. Not in it: the routing
// cache filled in play (aas_routingCacheKB a type), areas with more reaches than the hull's mix, the editor.
// Issue 7, what it covers (K5 fix F1, fix/F1/ram): the figure follows a type's reaches, not only its areas. The engine's
// own count (idAASFileLocal::MemorySize, travel times, cache index) is 1.09 MB for admin aas48 at 4.9 reaches an area
// (2.34 MB here) and 128 MB for b16 aas96 at 3.4 (351 MB here); at 8.8-11 reaches an area (the hull, s15, vor x8k, b16
// aas48) it is within 1.15-1.31x of this figure. An upper estimate on small stock maps; kept, as the measured one.
struct TypeCount
{
	std::string type;
	uint64_t areas = 0, bytes = 0;
};
// From counts: one row a type (its bytes filled in from its areas), then "total". The other two forms read the counts
// from overlays or from their headers and give the same rows.
inline std::vector<TypeCount> PostBakeCounter( const std::vector<TypeCount>& types )
{
	std::vector<TypeCount> rows;
	TypeCount total;
	total.type = "total";
	for( const TypeCount& in : types )
	{
		TypeCount t;
		t.type = in.type;
		t.areas = in.areas;
		t.bytes = EstimateRamBytes( t.areas );
		total.areas += t.areas;
		total.bytes += t.bytes;
		rows.push_back( t );
	}
	rows.push_back( total );
	return rows;
}
inline std::vector<TypeCount> PostBakeCounter( const std::vector<const Overlay*>& overlays )
{
	std::vector<TypeCount> types;
	for( const Overlay* ov : overlays )
	{
		if( ov )
		{
			TypeCount t;
			t.type = ov->data.type;
			t.areas = static_cast<uint64_t>( ( std::max )( ov->result.summary.areas, int64_t( 0 ) ) );
			types.push_back( t );
		}
	}
	return PostBakeCounter( types );
}
inline std::vector<TypeCount> PostBakeCounter( const std::vector<const OverlayHeader*>& headers )
{
	std::vector<TypeCount> types;
	for( const OverlayHeader* h : headers )
	{
		if( h )
		{
			TypeCount t;
			t.type = h->type;
			t.areas = static_cast<uint64_t>( ( std::max )( h->summary.areas, int64_t( 0 ) ) );
			types.push_back( t );
		}
	}
	return PostBakeCounter( types );
}
// the share of the 16 GB budget, in tenths of a percent (for a "12.3 %" label without floating point formatting)
inline uint64_t BudgetPermille( uint64_t bytes )
{
	return ( bytes * 1000 + RAM_BUDGET_BYTES / 2 ) / RAM_BUDGET_BYTES;
}

// ------------------------------------------------------------------------------------------------------------------
// The readers' shared rules (issue 8)
// ------------------------------------------------------------------------------------------------------------------
// Why the compiler refused a type, from the summary alone (enough for a type list and the post-bake counter): the
// first that holds of the over-cap areas, the travel times, the tree depth. Empty when the summary does not say (not
// refused, or refused for its tree depth by an rbdmap before issue 8).
inline std::string RefusalReason( const Summary& s, const Settings& st )
{
	if( s.overCap > 0 )
	{
		return std::to_string( s.overCap ) + ( s.overCap == 1 ? " area" : " areas" ) + " over the reach cap of " +
		       std::to_string( st.reachCap ? st.reachCap : REACH_CAP_DEFAULT );
	}
	if( s.travelTimes > AV_MAX_AREA_TRAVEL_TIMES )
	{
		return std::to_string( s.travelTimes ) + " travel times, over " + std::to_string( AV_MAX_AREA_TRAVEL_TIMES );
	}
	if( s.treeDepth > AV_MAX_AAS_TREE_DEPTH )
	{
		return "area tree " + std::to_string( s.treeDepth ) + " deep, over " + std::to_string( AV_MAX_AAS_TREE_DEPTH );
	}
	return std::string();
}
// Fable finding 5: how far back and up a "show problem" view stands from the problem's place (the game's aasVis goto
// and the editor's problem table, both 45 degrees down): for the kinds whose floor is a component's u^2 (island,
// sealedIsland, trap, entryOnly, monsterIsland, startsApart) the side of a square of that floor, else 128 u; always
// within [SHOW_MIN, SHOW_MAX]. A 216 u pillar top: 216; a 1072 u post top: 1072 (it fills about a third of the view).
constexpr double SHOW_MIN = 128, SHOW_MAX = 4096;
inline double ShowDistance( int kind, double floor )
{
	const bool component = kind == K_ISLAND || kind == K_SEALEDISLAND || kind == K_TRAP || kind == K_ENTRYONLY ||
	                       kind == K_MONSTERISLAND || kind == K_STARTSAPART;
	const double side = component && floor > 0 ? std::sqrt( floor ) : 0;
	return ( std::min )( ( std::max )( side, SHOW_MIN ), SHOW_MAX );
}

} // namespace aasvis

#if defined( _MSC_VER ) && !defined( __clang__ )
#pragma float_control( pop )
#elif defined( __clang__ )
#pragma float_control( pop )
#elif defined( __GNUC__ )
#pragma GCC pop_options
#endif

#endif // AASVIS_H
