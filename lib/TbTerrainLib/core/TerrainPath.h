#ifndef TERRAIN_PATH_H
#define TERRAIN_PATH_H

#include <climits>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "TerrainEdit.h"

// LF3, the path tool (package LF; plans/single-map/2C/T/gen/README.md 3.1 rulings 6, 7, 9 and 3.4 rulings 3, 5): points
// clicked on the terrain, a preset and its sliders become the stamp columns of the existing Carve (the cut) and Add (a
// ramp's fill), read against the surface of an EditSet, and a readout (the AAS types that fit, the worst grade, the
// thinnest roof). No Qt, no document. Every height is a pure function of world-lattice integers, the points and the
// settings: double only, + - * /, floor, sqrt, fabs and comparisons, contraction off (TC2).
namespace terrainedit {

enum PathPreset : uint8_t { PATH_CANYON = 0, PATH_TUNNEL = 1, PATH_CAVE = 2, PATH_RAMP = 3, PATH_PRESETS = 4 };
const char* PathPresetWord( uint8_t preset );                 // canyon, tunnel, cave, ramp

struct PathPoint { double x, y, z; };                         // map frame; z = the surface where it was clicked

// The sliders (3.1 ruling 9). The floor runs straight between the points: at the first and the last point it is the
// clicked surface (a canyon's risen ends, 3.4 ruling 3; a tunnel's or a cave's mouths), at the inner points `depth`
// below it. A ramp's floor is the clicked surface at every point: the cut and the fill meet it.
struct PathSettings {
    uint8_t preset = PATH_CANYON;
    int32_t width = 320;      // half width (canyon, ramp) or radius (tunnel, cave), 64..2048
    int32_t depth = 384;      // canyon, tunnel, cave: the floor below the clicked surface at the inner points, 0..4096
    int32_t roof = 160;       // tunnel, cave: floor to ceiling on the axis, 64..1024
    int32_t talus = 0;        // 0 = vertical walls, the default riser (3.1 ruling 3); else the run of a slope, 0..2048
    int32_t wander = 0;       // the axis meanders up to this far off the line between two points, 0..2048
    int32_t minRoof = 64;     // tunnel, cave: where less rock would stay over the cut, it opens to the sky, 16..1024
    int32_t vary = 40;        // cave: the radius varies by up to this percent along the path (the height by half), 0..80
    bool arch = true;         // tunnel, cave: an arched ceiling, else flat
    bool risenEnds = true;    // canyon: the end points' floor at the surface, a way in for the AI (else walled ends)
    bool levelFloor = false;  // canyon (fix round 2): the floor straight along the axis between the first and the last
                              // point cut to depth (a river valley never runs uphill there); the ends rise as set
    int32_t seed = 1;         // the wander and the cave's variation
};
// The sliders' ranges (fix round 1, F3): ClampPathSettings and the tool's option bar both read them.
constexpr int32_t PATH_WIDTH_MIN = 64, PATH_WIDTH_MAX = 2048, PATH_DEPTH_MAX = 4096, PATH_ROOF_MIN = 64, PATH_ROOF_MAX = 1024;
constexpr int32_t PATH_TALUS_MAX = 2048, PATH_WANDER_MAX = 2048, PATH_MINROOF_MIN = 16, PATH_MINROOF_MAX = 1024, PATH_VARY_MAX = 80;
PathSettings PathDefaults( uint8_t preset );                  // a preset's starting sliders (tunnel, cave 240 / 160)
void ClampPathSettings( PathSettings* s );                    // into the ranges above

constexpr uint32_t PATH_MAX_POINTS = 64;
constexpr double PATH_MAX_LENGTH = 32768.0;                   // along the axis
constexpr int32_t PATH_SKY = 1 << 19;                         // a cut's top that opens it to the sky (Carve clamps it)
constexpr int32_t PATH_STEP_HEIGHT = 18;                      // aas.def maxStepHeight: a floor this near the ground meets it
constexpr double PATH_GRADE_WARN = 0.5, PATH_GRADE_REFUSE = 1.0;   // rise over run along the floor (the first design)
constexpr uint32_t PATH_MAX_SPANS = 3;                        // spans a triangle may hold after the cut (the first design)
constexpr int32_t PATH_OPEN = INT32_MAX;                      // a headroom with no roof over it

// A path's geometry on one lattice step, before any surface is read: the axis (the points, and with wander the meander
// between them every half step) and, for each lattice vertex near it, the distance to the axis and the floor height and
// the length along the axis at the nearest axis point (on a tie the earlier segment's).
struct PathAxisPoint { double x, y, z, s; };                  // z = the floor, s = the length along the axis
struct PathGeometry {
    uint16_t step = 0;
    std::vector<PathAxisPoint> axis;
    double length = 0;
    double reach = 0;                                         // how far from the axis a stamp column can lie
    int64_t I0 = 0, J0 = 0;                                   // the lattice box of the columns: I0 .. I0 + ni - 1
    int32_t ni = 0, nj = 0;
    std::vector<double> d, z, s;                              // per vertex of the box, row-major (J, then I)
    std::vector<uint8_t> beyond;                              // 1 / 2: the vertex lies past the first / last point
    std::string refused;                                      // non-empty: why there is no geometry
    std::vector<PathPoint> points;                            // the clicked points (fix round 2: the depth that fits)
};
bool BuildPathGeometry( const std::vector<PathPoint>& points, const PathSettings& s, uint16_t step, PathGeometry* out );
// The tile positions (tx, ty) holding a lattice vertex within reach, ascending (ty, tx); the caller adds the ring.
void PathTiles( const PathGeometry& g, std::vector<std::pair<int32_t, int32_t>>* tiles );

// The surface the builder reads from an EditSet: at each world lattice vertex the highest sample of the set's tiles of
// one step, and each column's diagonal and largest span count. Tiles of another step are left out and counted.
class PathSurface {
public:
    PathSurface( const EditSet& s, uint16_t step );
    uint16_t Step() const { return m_step; }
    uint32_t OtherSteps() const { return m_otherSteps; }
    bool Ground( int64_t I, int64_t J, int32_t* z ) const;
    bool Bottom( int64_t I, int64_t J, int32_t* z ) const;                      // the lowest sample: the solid's bottom
    bool Column( int64_t I, int64_t J, uint8_t* diag, uint32_t* spans ) const;   // south-west corner (I, J); false: a hole
private:
    struct Col { uint8_t diag; uint32_t spans; bool hole; };
    uint16_t m_step;
    uint32_t m_otherSteps = 0;
    std::unordered_map<uint64_t, int32_t> m_ground, m_bottom;
    std::unordered_map<uint64_t, Col> m_cols;
};

// The AAS boxes of rbdoom's base/def/aas.def (half width, height) in its order: aas48, aas96, guardian, mancubus,
// sabaoth, cyberdemon.
struct PathBox { const char* name; int32_t half, height; };
constexpr uint32_t PATH_BOXES = 6;
extern const PathBox PathBoxes[PATH_BOXES];

enum PathVerdict : uint8_t { PATH_OK = 0, PATH_WARN = 1, PATH_REFUSED = 2 };
struct PathReadout {
    uint8_t verdict = PATH_REFUSED;
    std::string why;                      // the first refusal or warning ("grade 0.62 over 0.5"); empty when OK
    double length = 0;
    double worstGrade = 0;                // the steepest stretch of the floor along the axis, rise over run
    int32_t thinnestRoof = -1;            // the least rock kept over the cut; -1 = no roof
    int32_t headroom[PATH_BOXES] = {};    // the least headroom each box finds along the cut; -1 = too narrow somewhere
    uint8_t fits = 0;                     // bit k: PathBoxes[k] passes the whole cut
    uint32_t columns = 0;                 // stamp columns (cut and fill)
    uint32_t offTerrain = 0;              // vertices of the band no tile holds (left out of the stamp)
    uint32_t spansAfter = 0;              // the most spans a touched column can hold after the cut
    uint32_t throughBottom = 0;           // cut columns whose floor would lie under the solid's bottom (+ 4)
    int32_t floorLo = 0, floorHi = 0;     // the floor's range
};
struct PathStamp { std::vector<StampCol> cut, fill; PathReadout readout; };
// The stamp for Carve (the cut) and Add (the fill, ramps only), ascending (J, I), and the readout. A refused readout
// comes with empty lists.
void BuildPathStamp( const PathGeometry& g, const PathSettings& s, const PathSurface& surface, PathStamp* out );

// Fix round 2: why Depth changes nothing, or null. A canyon of two points with risen ends has both points on the surface
// (the floor runs straight between them), so it has no inner point to lower.
const char* PathDepthNote( const PathSettings& s, size_t points );

} // namespace terrainedit
#endif // TERRAIN_PATH_H
