#ifndef TERRAIN_FIELD_H
#define TERRAIN_FIELD_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "TerrainEdit.h"

// LF1/LF2 (package LF, plans/single-map/2C/T/gen/README.md 3.4): the generator's landforms. A field tile is a pure function
// of world-lattice integers and the settings: integer hash, + - * /, floor, fabs and comparisons in double only (no sin,
// cos, exp, pow, log, atan2, hypot, float), so tiles made in separate calls stitch and every compiler gives the same bytes.
// The finish replaces the fit (3.4 ruling 1): tops on a Z quantum, an optional facet, the closer-ends diagonal (ruling 4).
// Generate's GEN_FLAT and GEN_NOISE are not touched.
namespace terrainedit {

enum FieldShape : uint8_t { FIELD_NOISE = 0, FIELD_DUNES = 1 };
enum ShelfKind : uint8_t { SHELF_NONE = 0, SHELF_TERRACES = 1, SHELF_MESA = 2 };

// z values map frame; the field runs 0..1 and its top is floor + height * field
struct FieldParams {
    int16_t tx = 0, ty = 0;      // the tile: origin (1024 tx, 1024 ty, originZ)
    int32_t originZ = 0;
    uint16_t step = 128;
    int32_t base = 0;            // the solid's bottom
    int32_t floor = 256;         // the top where the field is 0
    int32_t height = 320;        // the top where it is 1, above floor
    uint8_t shape = FIELD_NOISE;
    int32_t size = 2048;         // noise: the base wavelength; dunes: the crest spacing (units)
    double sharpness = 0.0;      // noise 0..1: 0 rolling, 1 ridged crests (with a domain warp)
    double erosion = 0.0;        // noise 0..1: each octave damped by the slope of the octaves below (3.4 ruling 6)
    double detail = 0.67;        // noise 0..1: the weight of each finer octave (0 = one octave)
    int32_t wind = 37;           // dunes: the direction the wind blows toward, whole degrees (0 = +X, 90 = +Y)
    int32_t seed = 1;
    int32_t quantum = 16;        // the finish: every top a multiple of it (1..256)
    int32_t facet = 0;           // the finish: 0 none, else 2 or 4 steps (units): tops read on that lattice and interpolated
    uint8_t shelf = SHELF_NONE;  // LF2
    int32_t levels = 4;          // terraces: shelves; mesa: tiers above the ground
    int32_t riser = 128;         // the height of one riser
    bool ramp = false;           // ramp risers instead of walls (ruling 3: walls are the default)
    double breaks = 0.5;         // walls 0..1: the share a second noise opens into ramps (3.4 ruling 3)
    double cover = 0.4;          // mesa 0..1: about the plateaus' share of the ground
    const char* mats[3] = { nullptr, nullptr, nullptr };   // floor (top caps), bottom, cliff (sides and steep top caps)
};

enum FieldPreset : uint8_t { PRESET_PLAINS = 0, PRESET_HILLS, PRESET_DUNES, PRESET_RIDGES, PRESET_MESA, PRESET_TERRACES, PRESET_COUNT };
enum FieldDetail : uint8_t { DETAIL_FINE = 0, DETAIL_MEDIUM, DETAIL_COARSE };
// A preset (LF1 item 4, LF2 item 2): its shape and sliders into *p and the finish at its detail (FieldPresetDetail); the
// tile, origin, step, base, seed and materials are kept. False for an unknown preset, *p unchanged.
bool SetFieldPreset( uint8_t preset, FieldParams* p );
uint8_t FieldPresetDetail( uint8_t preset );   // Ridges coarse, the others medium
// The Detail choice (LF1 item 3) at p->step: fine = quantum 8, medium = quantum 16, coarse = facet 256 on 16 (the facet's
// corners on 16, so quantum 8 between them; at step 256 the facet is the lattice itself, so coarse = medium there).
void SetFieldDetail( uint8_t detail, FieldParams* p );
// 0 when the settings hold, else the diagnostic code that refuses them (step, range, material).
uint32_t CheckField( const FieldParams& p );
// The smallest size (units) a shape keeps its first octave at: 4 lattice steps for the noise, 8 for dunes. The noise drops
// every finer octave shorter than 4 steps and ridges none shorter than 8 (README section 1).
int32_t FieldMinSize( uint16_t step, uint8_t shape );
// One tile at (p.tx, p.ty) with generation 0 records. REFUSED with the first diagnostic (the settings, a top out of range,
// or Validate on the tile) leaves *out untouched; EXACT moves the tile in, changed = its records (columns, spans, samples).
// One sheet: a span a triangle. A triangle takes the lowest level of its three vertices, so a level change is a vertical
// wall along a triangle edge; a vertex holds a top sample for each level its triangles use.
KOut GenerateField( const FieldParams& p, ETile* out );

// What OK would add (LF1 item 6), on the packed tiles: the unique planes of the tiles alone (LiveBudget::AddCounted of
// their keys), the tops' z range and, for LF2, the walk islands. Tiles must be Validate-accepted; planes is SIZE_MAX when
// the budget refuses them. cancel, when given, is polled between tiles and between the islands' phases; a readout cut
// short by it is incomplete (the caller drops it).
struct FieldReadout { size_t tiles = 0, planes = 0; int32_t zmin = 0, zmax = 0; std::vector<uint32_t> islands; };
FieldReadout ReadFields( const std::vector<const exact::terrain::Tile*>& tiles, bool islands,
                         const std::atomic<bool>* cancel = nullptr );
// The walk-islands estimate (LF2 item 4): the floor top caps (IsFloor at the AAS's 0.7) of each triangle's top span,
// joined across a shared lattice edge when both ends step at most maxStep (the AAS's 18); the component sizes in caps,
// largest first.
std::vector<uint32_t> WalkIslands( const std::vector<const exact::terrain::Tile*>& tiles, int32_t maxStep,
                                   const std::atomic<bool>* cancel = nullptr );

} // namespace terrainedit
#endif // TERRAIN_FIELD_H
