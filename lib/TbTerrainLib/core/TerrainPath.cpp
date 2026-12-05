#include "TerrainPath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace terrainedit {
namespace {

// LF3's own copy of the review's gradient noise (review-fable/lfr.cpp GNoise): an integer hash, a quintic fade, double
// only. It gives the wander and the cave's variation; a pure function of its arguments on every compiler.
uint32_t Hash( int32_t x, int32_t y, int32_t seed, uint32_t salt ) {
    uint32_t h = uint32_t( seed ) ^ salt;
    h ^= uint32_t( x ) + 0x9e3779b9u + ( h << 6u ) + ( h >> 2u );
    h ^= uint32_t( y ) + 0x85ebca6bu + ( h << 6u ) + ( h >> 2u );
    h ^= h >> 16u; h *= 0x7feb352du; h ^= h >> 15u; h *= 0x846ca68bu; h ^= h >> 16u;
    return h;
}
double Fade( double t ) { return t * t * t * ( t * ( t * 6.0 - 15.0 ) + 10.0 ); }
double Noise( double x, double y, int32_t seed ) {
    static const double g[8][2] = { { 2, 1 }, { 1, 2 }, { -1, 2 }, { -2, 1 }, { -2, -1 }, { -1, -2 }, { 1, -2 }, { 2, -1 } };
    const double fx = std::floor( x ), fy = std::floor( y );
    const int32_t ix = int32_t( fx ), iy = int32_t( fy );
    const double tx = x - fx, ty = y - fy;
    double v[4];
    for ( int32_t k = 0; k < 4; ++k ) {
        const uint32_t h = Hash( ix + ( k & 1 ), iy + ( k >> 1 ), seed, 0x51edu ) >> 29;
        v[k] = g[h][0] * ( tx - double( k & 1 ) ) + g[h][1] * ( ty - double( k >> 1 ) );
    }
    const double u = Fade( tx ), w = Fade( ty );
    const double a = v[0] + ( v[1] - v[0] ) * u, b = v[2] + ( v[3] - v[2] ) * u;
    const double n = ( a + ( b - a ) * w ) * 0.6324555320336759;
    return n < -1.0 ? -1.0 : ( n > 1.0 ? 1.0 : n );
}
int32_t Round( double v ) { return int32_t( std::floor( v + 0.5 ) ); }
int64_t FloorDiv( int64_t a, int64_t b ) { return a >= 0 ? a / b : -( ( -a + b - 1 ) / b ); }
uint64_t Key( int64_t I, int64_t J ) { return ( uint64_t( uint32_t( int32_t( I ) ) ) << 32 ) | uint32_t( int32_t( J ) ); }
int32_t ClampInt( int32_t v, int32_t lo, int32_t hi ) { return v < lo ? lo : ( v > hi ? hi : v ); }

// The radius (or half width) and the roof height at a length s along the axis: a cave's vary along the path.
void Size( const PathSettings& s, double along, double* radius, double* roof ) {
    *radius = double( s.width ); *roof = double( s.roof );
    if ( s.preset != PATH_CAVE || s.vary <= 0 ) { return; }
    const double wave = std::max( 512.0, 4.0 * double( s.width ) );
    const double n = Noise( along / wave, 0.31, s.seed + 17 ), v = double( s.vary ) / 100.0;
    *radius = std::max( 64.0, double( s.width ) * ( 1.0 + v * n ) );
    *roof = std::max( 64.0, double( s.roof ) * ( 1.0 + 0.5 * v * n ) );
}
double MaxRadius( const PathSettings& s ) {
    return s.preset == PATH_CAVE ? double( s.width ) * ( 1.0 + double( s.vary ) / 100.0 ) : double( s.width );
}

// One stamp vertex as BuildPathStamp leaves it, for the readout: kind 0 = none, 1 = a cut column, 2 = a rim (the cut
// closes there); floor = the floor after the cut, ceil = the roof's underside or PATH_OPEN.
struct Vertex { uint8_t kind = 0; int32_t ground = 0, floor = 0, ceil = PATH_OPEN; };

} // namespace

const char* PathPresetWord( uint8_t preset ) {
    switch ( preset ) {
    case PATH_CANYON: return "canyon";
    case PATH_TUNNEL: return "tunnel";
    case PATH_CAVE: return "cave";
    case PATH_RAMP: return "ramp";
    default: return "path";
    }
}

const char* PathDepthNote( const PathSettings& s, size_t points ) {
    return s.preset == PATH_CANYON && s.risenEnds && s.depth > 0 && points == 2
        ? "both points are risen ends: add an inner point or turn Ends rise off" : nullptr;
}

PathSettings PathDefaults( uint8_t preset ) {
    PathSettings s;
    s.preset = preset < PATH_PRESETS ? preset : uint8_t( PATH_CANYON );
    switch ( s.preset ) {
    case PATH_TUNNEL: s.width = 240; s.depth = 384; s.roof = 160; break;
    case PATH_CAVE: s.width = 240; s.depth = 384; s.roof = 160; s.vary = 40; s.wander = 256; break;
    case PATH_RAMP: s.width = 192; s.depth = 0; break;
    default: break;
    }
    return s;
}

void ClampPathSettings( PathSettings* s ) {
    if ( s->preset >= PATH_PRESETS ) { s->preset = PATH_CANYON; }
    s->width = ClampInt( s->width, PATH_WIDTH_MIN, PATH_WIDTH_MAX );
    s->depth = ClampInt( s->depth, 0, PATH_DEPTH_MAX );
    s->roof = ClampInt( s->roof, PATH_ROOF_MIN, PATH_ROOF_MAX );
    s->talus = ClampInt( s->talus, 0, PATH_TALUS_MAX );
    s->wander = ClampInt( s->wander, 0, PATH_WANDER_MAX );
    s->minRoof = ClampInt( s->minRoof, PATH_MINROOF_MIN, PATH_MINROOF_MAX );
    s->vary = ClampInt( s->vary, 0, PATH_VARY_MAX );
}

const PathBox PathBoxes[PATH_BOXES] = {
    { "aas48", 24, 82 }, { "aas96", 47, 96 }, { "guardian", 100, 200 },
    { "mancubus", 61, 96 }, { "sabaoth", 86, 144 }, { "cyberdemon", 50, 300 } };

bool BuildPathGeometry( const std::vector<PathPoint>& points, const PathSettings& settings, uint16_t step, PathGeometry* out ) {
    *out = PathGeometry{};
    PathSettings s = settings; ClampPathSettings( &s );
    if ( step == 0 || 1024 % step ) { out->refused = "step"; return false; }
    if ( points.size() < 2 ) { out->refused = "two points"; return false; }
    if ( points.size() > PATH_MAX_POINTS ) { out->refused = "points"; return false; }
    for ( const PathPoint& p : points ) {
        if ( !( std::fabs( p.x ) < 131072.0 && std::fabs( p.y ) < 131072.0 && std::fabs( p.z ) < 131072.0 ) ) { out->refused = "range"; return false; }
    }
    out->step = step;
    // the floor at each point: the clicked surface at the ends (risen ends, mouths) and on a ramp, depth below it inside;
    // a canyon with walled ends keeps the depth at the ends too
    std::vector<double> floor( points.size() );
    size_t deep0 = points.size(), deep1 = 0;   // fix round 2: the first and the last point cut to depth
    for ( size_t i = 0; i < points.size(); ++i ) {
        const bool end = i == 0 || i + 1 == points.size();
        const bool atSurface = s.preset == PATH_RAMP || ( end && ( s.preset != PATH_CANYON || s.risenEnds ) );
        floor[i] = atSurface ? points[i].z : points[i].z - double( s.depth );
        if ( !atSurface ) { deep0 = std::min( deep0, i ); deep1 = i; }
    }
    // the axis: the points, and with wander a point every half step between two, moved off the line by the noise times an
    // envelope that is 0 at both points (the path still passes every clicked point)
    const double half = double( step ) / 2.0, wave = std::max( 1024.0, 8.0 * double( s.width ) );
    double along = 0;
    std::vector<size_t> at( points.size(), 0 );   // each point's index on the axis
    out->axis.push_back( PathAxisPoint{ points[0].x, points[0].y, floor[0], 0 } );
    for ( size_t i = 0; i + 1 < points.size(); ++i ) {
        const double ex = points[i + 1].x - points[i].x, ey = points[i + 1].y - points[i].y;
        const double len = std::sqrt( ex * ex + ey * ey );
        const int32_t m = s.wander > 0 && len > 0 ? int32_t( std::floor( len / half ) ) + 1 : 1;
        const double nx = len > 0 ? -ey / len : 0, ny = len > 0 ? ex / len : 0;
        for ( int32_t k = 1; k <= m; ++k ) {
            const double t = double( k ) / double( m );
            const double e = 16.0 * t * t * ( 1.0 - t ) * ( 1.0 - t );
            const double off = k < m ? double( s.wander ) * e * Noise( ( along + t * len ) / wave, 0.73, s.seed ) : 0.0;
            out->axis.push_back( PathAxisPoint{ points[i].x + t * ex + off * nx, points[i].y + t * ey + off * ny,
                                                floor[i] + t * ( floor[i + 1] - floor[i] ), 0 } );
        }
        at[i + 1] = out->axis.size() - 1;
        along += len;
    }
    for ( size_t k = 1; k < out->axis.size(); ++k ) {
        const double dx = out->axis[k].x - out->axis[k - 1].x, dy = out->axis[k].y - out->axis[k - 1].y;
        out->axis[k].s = out->axis[k - 1].s + std::sqrt( dx * dx + dy * dy );
    }
    // fix round 2, a canyon's level floor: between the first and the last point cut to depth the floor runs straight along
    // the axis (by its length), so a river valley never runs uphill there; the risen ends stay as they are
    if ( s.preset == PATH_CANYON && s.levelFloor && deep1 > deep0 ) {
        const PathAxisPoint a = out->axis[at[deep0]], b = out->axis[at[deep1]];
        for ( size_t k = at[deep0] + 1; b.s > a.s && k < at[deep1]; ++k ) { out->axis[k].z = a.z + ( b.z - a.z ) * ( ( out->axis[k].s - a.s ) / ( b.s - a.s ) ); }
    }
    out->length = out->axis.back().s;
    if ( out->length > PATH_MAX_LENGTH ) { out->refused = "length"; return false; }
    // the lattice box: the axis plus the reach (the widest radius, the talus and one step), then each vertex's nearest
    // axis point, segment by segment over the segment's own box (strictly nearer wins, so the earlier segment on a tie)
    out->reach = MaxRadius( s ) + double( s.talus ) + double( step );
    double x0 = out->axis[0].x, x1 = x0, y0 = out->axis[0].y, y1 = y0;
    for ( const PathAxisPoint& a : out->axis ) { x0 = std::min( x0, a.x ); x1 = std::max( x1, a.x ); y0 = std::min( y0, a.y ); y1 = std::max( y1, a.y ); }
    const double st = double( step );
    out->I0 = int64_t( std::floor( ( x0 - out->reach ) / st ) ); out->J0 = int64_t( std::floor( ( y0 - out->reach ) / st ) );
    const int64_t I1 = int64_t( std::floor( ( x1 + out->reach ) / st ) ) + 1, J1 = int64_t( std::floor( ( y1 + out->reach ) / st ) ) + 1;
    if ( ( I1 - out->I0 + 1 ) * ( J1 - out->J0 + 1 ) > ( int64_t( 1 ) << 22 ) ) { out->refused = "size"; return false; }
    out->ni = int32_t( I1 - out->I0 + 1 ); out->nj = int32_t( J1 - out->J0 + 1 );
    const size_t cells = size_t( out->ni ) * size_t( out->nj );
    out->d.assign( cells, 1e300 ); out->z.assign( cells, 0.0 ); out->s.assign( cells, 0.0 ); out->beyond.assign( cells, 0 );
    const size_t last = out->axis.size() - 2;
    for ( size_t k = 0; k + 1 < out->axis.size(); ++k ) {
        const PathAxisPoint& a = out->axis[k]; const PathAxisPoint& b = out->axis[k + 1];
        const double ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
        const int64_t i0 = std::max( out->I0, int64_t( std::floor( ( std::min( a.x, b.x ) - out->reach ) / st ) ) );
        const int64_t i1 = std::min( I1, int64_t( std::floor( ( std::max( a.x, b.x ) + out->reach ) / st ) ) + 1 );
        const int64_t j0 = std::max( out->J0, int64_t( std::floor( ( std::min( a.y, b.y ) - out->reach ) / st ) ) );
        const int64_t j1 = std::min( J1, int64_t( std::floor( ( std::max( a.y, b.y ) + out->reach ) / st ) ) + 1 );
        for ( int64_t J = j0; J <= j1; ++J ) {
            for ( int64_t I = i0; I <= i1; ++I ) {
                const double x = double( I ) * st, y = double( J ) * st;
                const double raw = len2 > 0 ? ( ( x - a.x ) * ex + ( y - a.y ) * ey ) / len2 : 0.0;
                const double t = raw < 0 ? 0 : ( raw > 1 ? 1 : raw );
                const double qx = a.x + t * ex - x, qy = a.y + t * ey - y, dist = std::sqrt( qx * qx + qy * qy );
                const size_t c = size_t( J - out->J0 ) * size_t( out->ni ) + size_t( I - out->I0 );
                if ( dist < out->d[c] ) {
                    out->d[c] = dist; out->z[c] = a.z + t * ( b.z - a.z ); out->s[c] = a.s + t * ( b.s - a.s );
                    out->beyond[c] = uint8_t( k == 0 && raw < 0 ? 1 : ( k == last && raw > 1 ? 2 : 0 ) );
                }
            }
        }
    }
    out->points = points;
    return true;
}

void PathTiles( const PathGeometry& g, std::vector<std::pair<int32_t, int32_t>>* tiles ) {
    tiles->clear();
    if ( !g.refused.empty() || !g.step ) { return; }
    std::set<std::pair<int32_t, int32_t>> found;   // (ty, tx)
    for ( int32_t J = 0; J < g.nj; ++J ) {
        for ( int32_t I = 0; I < g.ni; ++I ) {
            if ( !( g.d[size_t( J ) * size_t( g.ni ) + size_t( I )] < g.reach ) ) { continue; }
            const int64_t x = ( g.I0 + I ) * g.step, y = ( g.J0 + J ) * g.step;
            const int64_t tx = FloorDiv( x, 1024 ), ty = FloorDiv( y, 1024 );
            const bool ex = x % 1024 == 0, ey = y % 1024 == 0;   // a vertex on a tile edge belongs to both tiles
            for ( int64_t dy = ey ? -1 : 0; dy <= 0; ++dy ) {
                for ( int64_t dx = ex ? -1 : 0; dx <= 0; ++dx ) { found.emplace( int32_t( ty + dy ), int32_t( tx + dx ) ); }
            }
        }
    }
    for ( const auto& p : found ) { tiles->emplace_back( p.second, p.first ); }
}

PathSurface::PathSurface( const EditSet& s, uint16_t step ) : m_step( step ) {
    for ( const ETile* t : s.tiles ) {
        if ( !t || !t->N ) { continue; }
        if ( t->step != step ) { ++m_otherSteps; continue; }
        const int64_t I0 = t->origin[0] / int64_t( step ), J0 = t->origin[1] / int64_t( step );
        const uint32_t n = t->N;
        for ( uint32_t v = 0; v < t->vert.size(); ++v ) {
            if ( t->vert[v].empty() ) { continue; }
            int32_t z = INT32_MIN, lo = INT32_MAX;
            for ( const ESample& p : t->vert[v] ) { z = std::max( z, t->origin[2] + int32_t( p.z ) ); lo = std::min( lo, t->origin[2] + int32_t( p.z ) ); }
            const uint64_t key = Key( I0 + v % ( n + 1 ), J0 + v / ( n + 1 ) );
            const auto at = m_ground.find( key );
            if ( at == m_ground.end() ) { m_ground.emplace( key, z ); } else { at->second = std::max( at->second, z ); }
            const auto bt = m_bottom.find( key );
            if ( bt == m_bottom.end() ) { m_bottom.emplace( key, lo ); } else { bt->second = std::min( bt->second, lo ); }
        }
        for ( uint32_t c = 0; c < n * n; ++c ) {
            const size_t spans = std::max( t->tri[2 * c].size(), t->tri[2 * c + 1].size() );
            m_cols[Key( I0 + c % n, J0 + c / n )] = Col{ t->diag[c], uint32_t( spans ), ( t->colFlags[c] & exact::terrain::COL_HOLE ) != 0 };
        }
    }
}

bool PathSurface::Ground( int64_t I, int64_t J, int32_t* z ) const {
    const auto at = m_ground.find( Key( I, J ) );
    if ( at == m_ground.end() ) { return false; }
    *z = at->second; return true;
}

bool PathSurface::Bottom( int64_t I, int64_t J, int32_t* z ) const {
    const auto at = m_bottom.find( Key( I, J ) );
    if ( at == m_bottom.end() ) { return false; }
    *z = at->second; return true;
}

bool PathSurface::Column( int64_t I, int64_t J, uint8_t* diag, uint32_t* spans ) const {
    const auto at = m_cols.find( Key( I, J ) );
    if ( at == m_cols.end() || at->second.hole ) { return false; }
    *diag = at->second.diag; *spans = at->second.spans; return true;
}

// full = false (fix round 2): the cut columns and their count through the bottom only, for the depth search below
static void MakePathStamp( const PathGeometry& g, const PathSettings& settings, const PathSurface& surface, PathStamp* out, bool full ) {
    *out = PathStamp{};
    PathReadout& r = out->readout;
    for ( uint32_t k = 0; k < PATH_BOXES; ++k ) { r.headroom[k] = -1; }
    const auto refuse = [&]( std::string why ) { out->cut.clear(); out->fill.clear(); r.verdict = PATH_REFUSED; r.why = std::move( why ); };
    if ( !g.refused.empty() ) { refuse( g.refused ); return; }
    if ( surface.OtherSteps() ) { refuse( "steps: the path meets tiles of another step" ); return; }
    if ( surface.Step() != g.step ) { refuse( "step" ); return; }
    PathSettings s = settings; ClampPathSettings( &s );
    r.length = g.length;
    for ( size_t k = 0; k + 1 < g.axis.size(); ++k ) {
        const double dx = g.axis[k + 1].x - g.axis[k].x, dy = g.axis[k + 1].y - g.axis[k].y, run = std::sqrt( dx * dx + dy * dy );
        if ( run > 0 ) { r.worstGrade = std::max( r.worstGrade, std::fabs( g.axis[k + 1].z - g.axis[k].z ) / run ); }
    }
    const double st = double( g.step );
    const bool ramp = s.preset == PATH_RAMP, canyon = s.preset == PATH_CANYON;
    std::vector<Vertex> vx( g.d.size() );
    uint32_t open = 0;
    bool anyFloor = false;
    for ( int32_t J = 0; J < g.nj; ++J ) {
        for ( int32_t I = 0; I < g.ni; ++I ) {
            const size_t c = size_t( J ) * size_t( g.ni ) + size_t( I );
            const double d = g.d[c];
            if ( !( d < g.reach ) ) { continue; }
            double radius = 0, roof = 0; Size( s, g.s[c], &radius, &roof );
            const bool inside = d < radius;
            const bool ring = !inside && s.talus > 0 && d < radius + double( s.talus ) + st;
            if ( !inside && !ring ) { continue; }
            const int64_t gi = g.I0 + I, gj = g.J0 + J;
            int32_t ground = 0;
            if ( !surface.Ground( gi, gj, &ground ) ) { ++r.offTerrain; continue; }
            const int32_t floor = Round( g.z[c] );
            // across a talus ring the floor rises to the ground (it reaches it one step before the ring ends)
            const int32_t slope = inside ? floor : Round( double( floor ) + double( ground - floor ) * std::min( 1.0, ( d - radius ) / double( s.talus ) ) );
            Vertex& v = vx[c]; v.ground = ground;
            const auto rim = [&]( std::vector<StampCol>* list, int32_t z ) { list->push_back( StampCol{ int32_t( gi ), int32_t( gj ), z, z } ); };
            int32_t bottom = INT32_MIN; surface.Bottom( gi, gj, &bottom );
            const auto col = [&]( std::vector<StampCol>* list, int32_t lo, int32_t hi ) {
                if ( list == &out->cut && lo < bottom + exact::terrain::TERRAIN_MIN_THICKNESS ) { ++r.throughBottom; }
                list->push_back( StampCol{ int32_t( gi ), int32_t( gj ), lo, hi } );
            };
            if ( g.beyond[c] && ( !canyon || s.risenEnds ) ) {
                // past an open end (a canyon's risen ends, a tunnel's or a cave's mouths, a ramp's ends) the ground stays:
                // the floor meets it at the point, so the way in is open on every side, uphill too
                rim( &out->cut, ground ); if ( ramp ) { rim( &out->fill, ground ); }
                v.kind = 2; v.floor = ground; v.ceil = PATH_OPEN;
                continue;
            }
            // an open cut keeps a rim only at the ground: a rim below the ground beside a cut to the sky would leave an
            // overhanging wedge, so a vertex on a slope is cut to the sky from the slope's height instead
            if ( ramp ) {
                // the cut takes the ground down to the target (the floor inside, the slope across the talus), the fill
                // (Add, after the cut) raises it from the top the cut left
                int32_t top = ground;
                if ( ground > slope && slope <= ground - PATH_STEP_HEIGHT ) { col( &out->cut, slope, PATH_SKY ); top = slope; }
                else { rim( &out->cut, ground ); }
                if ( top < slope ) { col( &out->fill, top, slope ); } else { rim( &out->fill, top ); }
                v.kind = 1; v.floor = slope; v.ceil = PATH_OPEN;
                if ( inside && ground != slope ) { ++open; }
                if ( inside ) { r.floorLo = anyFloor ? std::min( r.floorLo, slope ) : slope; r.floorHi = anyFloor ? std::max( r.floorHi, slope ) : slope; anyFloor = true; }
                continue;
            }
            if ( ring ) {
                // walls are the default riser (3.1 ruling 3); a talus ring slopes instead: an open cut (a canyon, a tunnel
                // where its roof is open) runs up the slope to a rim at the ground, a buried cut closes its gap at the floor
                const bool buried = !canyon && floor <= ground - PATH_STEP_HEIGHT && ground - ( floor + Round( roof ) ) >= s.minRoof;
                if ( buried ) {
                    if ( d >= radius + double( s.talus ) ) { v = Vertex{}; continue; }
                    rim( &out->cut, floor ); v.kind = 2; v.floor = floor; v.ceil = floor;
                } else if ( slope > ground - PATH_STEP_HEIGHT ) {
                    rim( &out->cut, ground ); v.kind = 2; v.floor = ground; v.ceil = PATH_OPEN;
                } else {
                    col( &out->cut, slope, PATH_SKY ); v.kind = 1; v.floor = slope; v.ceil = PATH_OPEN;
                }
                continue;
            }
            if ( floor > ground - PATH_STEP_HEIGHT ) {
                // the floor meets the ground (the risen ends, the mouths): a rim at the ground, no step left
                rim( &out->cut, ground ); v.kind = 2; v.floor = ground; v.ceil = PATH_OPEN;
                continue;
            }
            int32_t hi = PATH_SKY;
            if ( !canyon ) {
                const double q = d / radius, h = s.arch ? roof * std::sqrt( std::max( 0.0, 1.0 - q * q ) ) : roof;
                hi = floor + std::max( 8, Round( h ) );
                if ( ground - hi < s.minRoof ) { hi = PATH_SKY; }   // too little rock would stay: open to the sky
            }
            col( &out->cut, floor, hi ); ++open;
            v.kind = 1; v.floor = floor; v.ceil = hi == PATH_SKY ? PATH_OPEN : hi;
            if ( hi != PATH_SKY ) { r.thinnestRoof = r.thinnestRoof < 0 ? ground - hi : std::min( r.thinnestRoof, ground - hi ); }
            r.floorLo = anyFloor ? std::min( r.floorLo, floor ) : floor; r.floorHi = anyFloor ? std::max( r.floorHi, floor ) : floor; anyFloor = true;
        }
    }
    r.columns = uint32_t( out->cut.size() + out->fill.size() );
    if ( !full ) { return; }
    // spans: a cut under a kept roof splits one span, so a column can gain one; the stroke counts again after the kernels
    const auto at = [&]( int64_t I, int64_t J ) -> const Vertex* {
        if ( I < g.I0 || J < g.J0 || I >= g.I0 + g.ni || J >= g.J0 + g.nj ) { return nullptr; }
        const Vertex& v = vx[size_t( J - g.J0 ) * size_t( g.ni ) + size_t( I - g.I0 )];
        return v.kind ? &v : nullptr;
    };
    for ( int32_t J = 0; J + 1 < g.nj; ++J ) {
        for ( int32_t I = 0; I + 1 < g.ni; ++I ) {
            const int64_t gi = g.I0 + I, gj = g.J0 + J;
            const Vertex* c[4] = { at( gi, gj ), at( gi + 1, gj ), at( gi, gj + 1 ), at( gi + 1, gj + 1 ) };
            if ( !c[0] && !c[1] && !c[2] && !c[3] ) { continue; }
            uint8_t diag = 0; uint32_t spans = 0;
            if ( !surface.Column( gi, gj, &diag, &spans ) ) { continue; }
            bool buried = false;
            for ( const Vertex* v : c ) { buried = buried || ( v && v->kind == 1 && v->ceil != PATH_OPEN ); }
            r.spansAfter = std::max( r.spansAfter, spans + ( buried ? 1u : 0u ) );
        }
    }
    // the headroom of each AAS box along the axis, every 16 units (fix round 1, F2: the AAS has no axis, so the box may
    // stand beside it). A place is the box (axis-aligned, as the AAS has it) at a point across the cut, 5 x 5 points over
    // its square. A point in a lattice triangle with three stamp corners reads the cut's floor and roof (a corner open to
    // the sky takes the ground in a triangle that keeps a roof elsewhere). A triangle with a corner outside the stamp
    // keeps its rock: the point stands on that triangle's ground (its corners' highest samples, never below its top) when
    // it is at most a step above the place's cut floor, else the rock blocks the place; a point off the terrain or in a
    // hole blocks it too. The room is the lowest roof over the highest floor. The first station tries places across the
    // cut, the axis first, then 16 more to either side up to the radius; each later station tries the place nearest the
    // one before and 16 to either side of it, so the places are one way through, never two disjoint ones
    const auto place = [&]( double cx, double cy, double h, double* room ) {
        double floorMax = -1e300, ceilMin = 1e300, rock = -1e300; bool roofed = false;
        for ( int32_t sy = 0; sy < 5; ++sy ) {
            for ( int32_t sx = 0; sx < 5; ++sx ) {
                const double px = ( cx + h * ( double( sx ) / 2.0 - 1.0 ) ) / st, py = ( cy + h * ( double( sy ) / 2.0 - 1.0 ) ) / st;
                const int64_t I = int64_t( std::floor( px ) ), J = int64_t( std::floor( py ) );
                const double fx = px - double( I ), fy = py - double( J );
                uint8_t diag = 0; uint32_t spans = 0;
                if ( !surface.Column( I, J, &diag, &spans ) ) { return false; }
                int64_t vi[3], vj[3]; double w[3];
                if ( diag == 0 ) {
                    if ( fy <= fx ) { vi[0] = I; vj[0] = J; vi[1] = I + 1; vj[1] = J; vi[2] = I + 1; vj[2] = J + 1; w[0] = 1 - fx; w[1] = fx - fy; w[2] = fy; }
                    else { vi[0] = I; vj[0] = J; vi[1] = I + 1; vj[1] = J + 1; vi[2] = I; vj[2] = J + 1; w[0] = 1 - fy; w[1] = fx; w[2] = fy - fx; }
                } else {
                    if ( fx + fy <= 1 ) { vi[0] = I; vj[0] = J; vi[1] = I + 1; vj[1] = J; vi[2] = I; vj[2] = J + 1; w[0] = 1 - fx - fy; w[1] = fx; w[2] = fy; }
                    else { vi[0] = I + 1; vj[0] = J; vi[1] = I + 1; vj[1] = J + 1; vi[2] = I; vj[2] = J + 1; w[0] = 1 - fy; w[1] = fx + fy - 1; w[2] = 1 - fx; }
                }
                const Vertex* v[3] = { at( vi[0], vj[0] ), at( vi[1], vj[1] ), at( vi[2], vj[2] ) };
                if ( !v[0] || !v[1] || !v[2] ) {
                    double ground = 0;
                    for ( int32_t q = 0; q < 3; ++q ) {
                        int32_t z = 0;
                        if ( !surface.Ground( vi[q], vj[q], &z ) ) { return false; }
                        ground += w[q] * double( z );
                    }
                    rock = std::max( rock, ground );
                    continue;
                }
                double f = 0, ceil = 0; bool roof = false;
                for ( int32_t q = 0; q < 3; ++q ) { f += w[q] * double( v[q]->floor ); roof = roof || v[q]->ceil != PATH_OPEN; }
                if ( roof ) { for ( int32_t q = 0; q < 3; ++q ) { ceil += w[q] * double( v[q]->ceil == PATH_OPEN ? v[q]->ground : v[q]->ceil ); } }
                floorMax = std::max( floorMax, f );
                if ( roof ) { ceilMin = std::min( ceilMin, ceil ); roofed = true; }
            }
        }
        if ( floorMax < -1e299 || rock > floorMax + double( PATH_STEP_HEIGHT ) ) { return false; }
        floorMax = std::max( floorMax, rock );
        *room = roofed ? std::floor( ceilMin - floorMax ) : double( PATH_OPEN );
        return true;
    };
    for ( uint32_t b = 0; b < PATH_BOXES; ++b ) {
        const double h = double( PathBoxes[b].half ), need = double( PathBoxes[b].height );
        int64_t worst = PATH_OPEN; bool blocked = false, started = false;
        double lastX = 0, lastY = 0, lastNx = 0, lastNy = 0;   // the place chosen at the station before, its cross line
        // a place passes when the box stands there with its height; once the box has failed on height, standing will do
        const auto passes = [&]( double x, double y, double* room ) {
            return place( x, y, h, room ) && ( *room >= need || double( worst ) < need );
        };
        for ( size_t k = 0; k + 1 < g.axis.size() && !blocked; ++k ) {
            const PathAxisPoint& a = g.axis[k]; const PathAxisPoint& e = g.axis[k + 1];
            const double dx = e.x - a.x, dy = e.y - a.y, run = std::sqrt( dx * dx + dy * dy );
            const double nx = run > 0 ? -dy / run : 0.0, ny = run > 0 ? dx / run : 0.0;
            const int32_t n = int32_t( std::floor( run / 16.0 ) ) + 1, stations = n + ( k + 2 == g.axis.size() ? 1 : 0 );
            for ( int32_t m = 0; m < stations && !blocked; ++m ) {
                const double t = m >= n ? 1.0 : ( run > 0 ? std::min( 1.0, double( m ) * 16.0 / run ) : 0.0 );
                const double cx = a.x + t * dx, cy = a.y + t * dy;
                double radius = 0, roof = 0; Size( s, a.s + t * ( e.s - a.s ), &radius, &roof );
                const int32_t reach = int32_t( std::floor( radius / 16.0 ) );
                bool found = false; double best = 0, bestSide = 0, room = 0;
                const auto take = [&]( double side, double r ) { found = true; best = r; bestSide = side; };
                if ( !started ) {
                    // the first station: across the cut, the axis first, the first place that passes, else the roomiest
                    for ( int32_t c = 0; c <= 2 * reach; ++c ) {
                        const double side = ( c % 2 ? 16.0 : -16.0 ) * double( ( c + 1 ) / 2 );
                        if ( !place( cx + side * nx, cy + side * ny, h, &room ) ) { continue; }
                        if ( !found || room > best ) { take( side, room ); }
                        if ( room >= need ) { break; }
                    }
                } else {
                    // ahead of the place before; else slide there sideways (16 at a time, through places that pass) and
                    // step ahead from the slid place; else, when nothing passes, the roomiest place ahead or beside
                    const double from = ( lastX - cx ) * nx + ( lastY - cy ) * ny;
                    if ( passes( cx + from * nx, cy + from * ny, &room ) ) { take( from, room ); }
                    for ( int32_t dir = -1; dir <= 1 && !found; dir += 2 ) {
                        for ( int32_t j = 1; j <= 2 * reach && !found; ++j ) {
                            const double sx = lastX + double( dir * 16 * j ) * lastNx, sy = lastY + double( dir * 16 * j ) * lastNy;
                            double slid = 0;
                            if ( !passes( sx, sy, &slid ) ) { break; }
                            const double side = ( sx - cx ) * nx + ( sy - cy ) * ny;
                            if ( passes( cx + side * nx, cy + side * ny, &room ) ) { take( side, room ); }
                        }
                    }
                    for ( int32_t c = 0; c < 3 && !found; ++c ) {
                        const double side = from + ( c % 2 ? 16.0 : -16.0 ) * double( ( c + 1 ) / 2 );
                        if ( place( cx + side * nx, cy + side * ny, h, &room ) && ( !found || room > best ) ) { take( side, room ); }
                    }
                }
                if ( !found ) { blocked = true; break; }
                started = true; lastX = cx + bestSide * nx; lastY = cy + bestSide * ny; lastNx = nx; lastNy = ny;
                worst = std::min( worst, int64_t( best ) );
            }
        }
        r.headroom[b] = blocked ? -1 : int32_t( std::max<int64_t>( worst, -1 ) );
        if ( !blocked && ( worst == PATH_OPEN || worst >= PathBoxes[b].height ) ) { r.fits = uint8_t( r.fits | ( 1u << b ) ); }
    }
    // the verdict: refusals first, then warnings
    char text[96];
    if ( !open ) { refuse( "empty: the floor is not below the ground anywhere" ); return; }
    if ( r.worstGrade > PATH_GRADE_REFUSE ) { std::snprintf( text, sizeof text, "grade %.2f over %.1f", r.worstGrade, PATH_GRADE_REFUSE ); refuse( text ); return; }
    if ( r.throughBottom ) {
        // fix round 2: the largest depth that fits. The cut only deepens with the depth (a vertex's floor sinks by a share
        // of it), so a search over the depth; each try builds the floor again from the points, cut columns only
        int32_t fits = -1, over = s.depth;
        while ( !ramp && !g.points.empty() && over - fits > 1 ) {
            const int32_t mid = fits + ( over - fits ) / 2;
            PathSettings t = s; t.depth = mid;
            PathGeometry h; PathStamp trial;
            const bool built = BuildPathGeometry( g.points, t, g.step, &h );
            if ( built ) { MakePathStamp( h, t, surface, &trial, false ); }
            if ( built && !trial.readout.throughBottom ) { fits = mid; } else { over = mid; }
        }
        std::snprintf( text, sizeof text, "depth: the floor goes through the terrain's bottom at %u columns", r.throughBottom );
        std::string why = text;
        if ( !ramp ) { why += fits >= 0 ? "; depth " + std::to_string( fits ) + " fits" : std::string( "; no depth fits" ); }
        refuse( std::move( why ) ); return;
    }
    if ( r.spansAfter > PATH_MAX_SPANS ) { std::snprintf( text, sizeof text, "spans %u over %u", r.spansAfter, PATH_MAX_SPANS ); refuse( text ); return; }
    r.verdict = PATH_OK;
    if ( r.worstGrade > PATH_GRADE_WARN ) { std::snprintf( text, sizeof text, "grade %.2f over %.1f", r.worstGrade, PATH_GRADE_WARN ); r.verdict = PATH_WARN; r.why = text; }
    else if ( !( r.fits & 1u ) ) { r.verdict = PATH_WARN; r.why = "no AAS type fits"; }
    else if ( r.offTerrain ) { std::snprintf( text, sizeof text, "%u columns off the terrain", r.offTerrain ); r.verdict = PATH_WARN; r.why = text; }
}

void BuildPathStamp( const PathGeometry& g, const PathSettings& settings, const PathSurface& surface, PathStamp* out ) {
    MakePathStamp( g, settings, surface, out, true );
}

} // namespace terrainedit
