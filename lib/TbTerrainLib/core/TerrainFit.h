#ifndef TERRAIN_FIT_H
#define TERRAIN_FIT_H

#include "TerrainEdit.h"

namespace terrainedit {
class LiveBudget;
struct FitCap { uint16_t tile; uint32_t column; uint8_t tri; uint32_t spanId; uint8_t bottom; };
struct FitMove { uint32_t cls; int32_t beforeZ, afterZ; };
struct FitRegion { exact::Plane key; std::vector<FitCap> caps; std::vector<FitMove> moves; };
struct FitOut {
    std::vector<FitRegion> regions;
    uint32_t trials = 0, budgetRejects = 0, constraintRejects = 0;
    uint32_t gateRejects = 0, keptCaps = 0, zApplyCalls = 0;
};

// V2: dirty class numbers refer to BuildClasses(s) at entry. An existing cap
// shares its exact key with a same-role edge neighbour. If none of that cap's
// samples is dirty, keep it and fix its samples. Retained regions extend only
// by zero-move joins. Other caps dissolve at dirty samples plus one edge ring.
// Each newly fitted region must preserve the document's unique-plane count.
// Growth checks moved-vertex order and incident-span thickness/volume directly;
// strict ZApply and ValidateSet/NewDiags run at the end, dropping the last region
// and retrying on refusal. Second-pass idempotence is measured, NOT guaranteed.
// All points must join; singleton regions do not move or fix samples. Input
// must meet M3.1 structural preconditions; plain maps, step128/256, tau0..255.
// document provides untouched-tile multiplicities without being mutated. Stored
// touched images may be pre-stroke; current EditSet images override them. Null
// means the count domain is exactly s.tiles. Guards never fold the document.
KOut AutoFit( EditSet& s, const uint32_t* dirtyClasses, uint32_t n, int32_t tau,
              FitOut* out, const LiveBudget* document = nullptr );

// Sorted unique classes in BuildClasses(after), matched by (tileId,sampleId).
// Changed map-frame Z and newly created samples are dirty; removed samples have
// no after-class. Class numbers must be remapped by sample ID on a second pass.
std::vector<uint32_t> DirtyClasses( const EditSet& before, const EditSet& after );
} // namespace terrainedit
#endif // TERRAIN_FIT_H
