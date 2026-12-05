#include "TerrainField.h"
#include "TerrainBudget.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <numeric>
#include <thread>
#include <utility>

namespace terrainedit {
namespace {
namespace et = exact::terrain;

KOut Refused( uint32_t code, int64_t a = 0 ) {
    const int32_t payload = int32_t( std::clamp<int64_t>( a, INT32_MIN, INT32_MAX ) );
    return KOut{ REFUSED, { KDiag{ code, UINT16_MAX, UINT32_MAX, UINT8_MAX, 0, 0, payload, 0 } }, 0 };
}
bool Unit( double x ) { return x >= 0.0 && x <= 1.0; }   // false for NaN
// StrokeZ.cpp's Hash32 (file-local there): the same function
uint32_t Hash( int32_t x, int32_t y, int32_t seed, uint32_t salt ) {
    uint32_t h = uint32_t( seed ) ^ salt;
    h ^= uint32_t( x ) + 0x9e3779b9u + ( h << 6u ) + ( h >> 2u );
    h ^= uint32_t( y ) + 0x85ebca6bu + ( h << 6u ) + ( h >> 2u );
    h ^= h >> 16u; h *= 0x7feb352du; h ^= h >> 15u; h *= 0x846ca68bu; h ^= h >> 16u; return h;
}
double Smooth( double a, double b, double x ) {
    double t = ( x - a ) / ( b - a ); t = t < 0.0 ? 0.0 : ( t > 1.0 ? 1.0 : t ); return t * t * ( 3.0 - 2.0 * t );
}
// Gradient noise, about -1..1: 8 integer gradients, quintic fade, scaled by 2 / sqrt(10) (lfr.cpp's GNoise, the same
// value); with its derivative in the noise's own coordinates when dx and dy are given.
double GNoise( double x, double y, int32_t seed, double* dx = nullptr, double* dy = nullptr ) {
    static const double g[8][2] = { { 2, 1 }, { 1, 2 }, { -1, 2 }, { -2, 1 }, { -2, -1 }, { -1, -2 }, { 1, -2 }, { 2, -1 } };
    const double fx = std::floor( x ), fy = std::floor( y ), tx = x - fx, ty = y - fy;
    const int32_t ix = int32_t( fx ), iy = int32_t( fy );
    double v[4]; const double* gk[4];
    for ( int k = 0; k < 4; ++k ) {
        gk[k] = g[Hash( ix + ( k & 1 ), iy + ( k >> 1 ), seed, 0x51edu ) >> 29];
        v[k] = gk[k][0] * ( tx - ( k & 1 ) ) + gk[k][1] * ( ty - ( k >> 1 ) );
    }
    const double u = tx * tx * tx * ( tx * ( tx * 6.0 - 15.0 ) + 10.0 ), w = ty * ty * ty * ( ty * ( ty * 6.0 - 15.0 ) + 10.0 );
    const double a = v[0] + ( v[1] - v[0] ) * u, b = v[2] + ( v[3] - v[2] ) * u, scale = 0.6324555320336759;
    if ( dx && dy ) {
        const double du = 30.0 * tx * tx * ( tx - 1.0 ) * ( tx - 1.0 ), dw = 30.0 * ty * ty * ( ty - 1.0 ) * ( ty - 1.0 );
        const double ax = gk[0][0] + ( gk[1][0] - gk[0][0] ) * u + ( v[1] - v[0] ) * du, ay = gk[0][1] + ( gk[1][1] - gk[0][1] ) * u;
        const double bx = gk[2][0] + ( gk[3][0] - gk[2][0] ) * u + ( v[3] - v[2] ) * du, by = gk[2][1] + ( gk[3][1] - gk[2][1] ) * u;
        *dx = ( ax + ( bx - ax ) * w ) * scale;
        *dy = ( ay + ( by - ay ) * w + ( b - a ) * dw ) * scale;
    }
    return ( a + ( b - a ) * w ) * scale;
}
// cos of 0..90 whole degrees times 2^20, rounded (dunes' wind, LF1 item 2): no sin or cos at run time, the same table under
// every compiler
const int32_t kCos[91] = {
    1048576, 1048416, 1047937, 1047139, 1046022, 1044586, 1042832, 1040760, 1038371, 1035666,
    1032646, 1029311, 1025662, 1021701, 1017429, 1012847, 1007956, 1002758, 997255, 991448,
    985339, 978930, 972223, 965219, 957922, 950333, 942454, 934288, 925838, 917105,
    908093, 898805, 889243, 879410, 869309, 858943, 848316, 837430, 826289, 814897,
    803256, 791370, 779244, 766880, 754282, 741455, 728402, 715127, 701634, 687928,
    674012, 659890, 645568, 631049, 616338, 601438, 586356, 571095, 555661, 540057,
    524288, 508360, 492277, 476044, 459665, 443147, 426494, 409711, 392803, 375776,
    358634, 341383, 324028, 306574, 289027, 271391, 253673, 235878, 218011, 200078,
    182083, 164033, 145934, 127789, 109606, 91389, 73145, 54878, 36595, 18300,
    0 };

// a lattice vertex's inputs: the field, the shelf coordinate (terraces: the field stretched so the levels cover the usual
// range of the noise; mesa: its mask), its wall level and whether a break opens its riser
struct Vertex { double v = 0, m = 0; int32_t wall = 0; bool open = false; };

struct Field {
    const FieldParams& p;
    int32_t f = 1;                 // facet in lattice steps
    int64_t qq = 1, lo = 4;        // the corner quantum (facet x quantum) and the lowest top (a multiple of it)
    double gain = 0, erode = 0, windX = 1, windY = 0, cut = 1, band = 0.25;
    explicit Field( const FieldParams& fp ) : p( fp ) {
        f = p.facet > 0 ? p.facet / p.step : 1;
        qq = int64_t( f ) * p.quantum;
        const int64_t need = int64_t( p.base ) + 4;   // TERRAIN_MIN_THICKNESS over the bottom
        lo = ( need / qq + ( need % qq > 0 ) ) * qq;
        gain = 0.75 * p.detail;
        erode = 6.0 * p.erosion;
        const int32_t d = ( ( p.wind % 360 ) + 360 ) % 360, quarter = d / 90, r = d % 90, c = kCos[r], s = kCos[90 - r];
        int32_t x = c, y = s;
        if ( quarter == 1 ) { x = -s; y = c; } else if ( quarter == 2 ) { x = -c; y = -s; } else if ( quarter == 3 ) { x = s; y = -c; }
        windX = x / 1048576.0; windY = y / 1048576.0;
        cut = 0.72 - 0.44 * p.cover;   // the mesa mask's threshold
    }
    // the noise (LF1 item 1): octaves from size down, each finer one shorter than 4 steps dropped and none shorter than 8
    // ridged; sharpness blends the smooth octave into a ridged one (1 - |n|)^2 and warps the domain; erosion damps each
    // octave by the slope (the derivative) of the octaves below it
    double Noise( double x, double y ) const {
        double wx = x, wy = y;
        if ( p.sharpness > 0.0 ) {
            const double wave = 1.5 * p.size, amount = 0.25 * p.sharpness * p.size;
            wx = x + amount * GNoise( x / wave, y / wave, p.seed + 5 );
            wy = y + amount * GNoise( x / wave, y / wave, p.seed + 6 );
        }
        const double shortest = 4.0 * p.step, ridgeShortest = 8.0 * p.step;
        double sum = 0, norm = 0, amp = 1, gx = 0, gy = 0, wave = p.size;
        for ( int32_t o = 0; o < 16 && wave >= shortest && amp > 0.0; ++o ) {
            const double s = wave >= ridgeShortest ? p.sharpness : 0.0;
            double dnx = 0, dny = 0;
            const double n = erode > 0.0 ? GNoise( wx / wave, wy / wave, p.seed + o * 131, &dnx, &dny ) : GNoise( wx / wave, wy / wave, p.seed + o * 131 );
            const double r = 1.0 - std::fabs( n ), term = ( 1.0 - s ) * ( 0.5 + 0.5 * n ) + s * r * r;
            const double k = 1.0 / ( 1.0 + erode * ( gx * gx + gy * gy ) );
            sum += amp * k * term; norm += amp;
            if ( erode > 0.0 ) {
                const double slope = ( 1.0 - s ) * 0.5 - 2.0 * s * r * ( n < 0.0 ? -1.0 : 1.0 );
                gx += amp * k * slope * dnx; gy += amp * k * slope * dny;
            }
            amp *= gain; wave *= 0.5;
        }
        return sum / norm;
    }
    // dunes (LF1 item 2; lfr.cpp 232-237): a sawtooth of the phase along the wind, warped; a smooth windward rise over 72 %
    // of the spacing, a straight lee face, the height varied by a slow noise
    double Dunes( double x, double y ) const {
        const double lambda = p.size, warp = 0.45 * GNoise( x * 5.0 / ( 12.0 * lambda ), y * 5.0 / ( 12.0 * lambda ), p.seed + 7 );
        const double phase = ( x * windX + y * windY ) / lambda + warp, fr = phase - std::floor( phase ), a = 0.72;
        const double profile = fr < a ? Smooth( 0.0, 1.0, fr / a ) : 1.0 - ( fr - a ) / ( 1.0 - a );
        return ( 0.55 + 0.45 * GNoise( x * 5.0 / ( 16.0 * lambda ), y * 5.0 / ( 16.0 * lambda ), p.seed + 19 ) ) * profile;
    }
    // the mesa mask: two smooth octaves at 1.5 sizes
    double Mask( double x, double y ) const {
        const double wave = 1.5 * p.size;
        const double a = 0.5 + 0.5 * GNoise( x / wave, y / wave, p.seed + 3001 );
        const double b = 0.5 + 0.5 * GNoise( 2.0 * x / wave, 2.0 * y / wave, p.seed + 3132 );
        return ( a + 0.5 * b ) / 1.5;
    }
    Vertex At( int32_t I, int32_t J ) const {
        const double x = double( I ) * p.step, y = double( J ) * p.step;
        Vertex r; r.v = p.shape == FIELD_DUNES ? Dunes( x, y ) : Noise( x, y );
        if ( p.shelf == SHELF_NONE ) { return r; }
        if ( p.shelf == SHELF_TERRACES ) {
            r.m = std::clamp( 2.0 * r.v - 0.5, 0.0, 1.0 );   // fBm keeps to about 0.25..0.75
            r.wall = std::min( p.levels - 1, int32_t( std::floor( r.m * p.levels ) ) );
        } else {
            r.m = Mask( x, y );
            r.wall = r.m < cut ? 0 : 1 + std::min( p.levels - 1, int32_t( std::floor( ( r.m - cut ) / ( 1.0 - cut ) * p.levels ) ) );
        }
        if ( !p.ramp && p.breaks > 0.0 ) {
            const double wave = 14.0 * p.step;
            r.open = GNoise( x / wave, y / wave, p.seed + 77 ) > 1.0 - 2.0 * p.breaks;
        }
        return r;
    }
    // a vertex's level: 0 = the field (no shelves), the ramp form, or a break in a wall; 1 + its wall level otherwise
    int32_t Level( const Vertex& r ) const { return p.shelf == SHELF_NONE || p.ramp || r.open ? 0 : 1 + r.wall; }
    // the top of a level at a vertex, before the finish
    double Top( const Vertex& r, int32_t level ) const {
        const double ground = p.floor + p.height * r.v;
        if ( p.shelf == SHELF_NONE ) { return ground; }
        if ( p.shelf == SHELF_TERRACES ) {
            if ( level > 0 ) { return p.floor + double( level - 1 ) * p.riser; }
            const double q = r.m * p.levels; const int32_t l = std::min( p.levels - 1, int32_t( std::floor( q ) ) );
            return p.floor + ( l + ( l < p.levels - 1 ? Smooth( 0.5, 1.0, q - l ) : 0.0 ) ) * p.riser;
        }
        const double tier = double( p.floor ) + p.height;   // mesa: tier k stands at tier + k * riser
        if ( level == 1 ) { return ground; }
        if ( level > 1 ) { return tier + double( level - 1 ) * p.riser; }
        if ( r.m < cut ) { return ground + ( tier + p.riser - ground ) * Smooth( cut - band, cut, r.m ); }
        const double q = ( r.m - cut ) / ( 1.0 - cut ) * p.levels; const int32_t k = std::min( p.levels - 1, int32_t( std::floor( q ) ) );
        return tier + ( 1 + k + ( k < p.levels - 1 ? Smooth( 0.5, 1.0, q - k ) : 0.0 ) ) * p.riser;
    }
    // the finish at a corner of the facet lattice: on a multiple of facet x quantum, at least lo
    int64_t Snap( double z ) const {
        const int64_t r = int64_t( std::floor( z / double( qq ) + 0.5 ) ) * qq;
        return r < lo ? lo : r;
    }
};

// the closer-ends diagonal (lfr.cpp 99-106, diagMode 1): the diagonal whose two end tops are closer; a tie keeps the
// checkerboard of (I + J)
uint8_t CloserEnds( int64_t sw, int64_t se, int64_t nw, int64_t ne, int64_t I, int64_t J ) {
    const int64_t a = std::llabs( sw - ne ), b = std::llabs( se - nw );
    return a == b ? uint8_t( ( uint64_t( I ) + uint64_t( J ) ) & 1 ) : uint8_t( a < b ? 0 : 1 );
}
} // namespace

bool SetFieldPreset( uint8_t preset, FieldParams* p ) {
    if ( !p || preset >= PRESET_COUNT ) { return false; }
    FieldParams& r = *p;
    r.shape = FIELD_NOISE; r.floor = 256; r.sharpness = 0.0; r.erosion = 0.0; r.detail = 0.67; r.wind = 37;
    r.shelf = SHELF_NONE; r.levels = 4; r.riser = 128; r.ramp = false; r.breaks = 0.5; r.cover = 0.4;
    switch ( preset ) {
        case PRESET_PLAINS: r.height = 128; r.size = 4096; r.detail = 0.5; break;
        case PRESET_HILLS: r.height = 320; r.size = 2048; break;
        case PRESET_DUNES: r.shape = FIELD_DUNES; r.height = 224; r.size = 1280; break;
        case PRESET_RIDGES: r.floor = 128; r.height = 1800; r.size = 4096; r.sharpness = 1.0; r.erosion = 0.5; break;
        case PRESET_MESA: r.height = 160; r.size = 2048; r.detail = 0.5; r.shelf = SHELF_MESA; r.levels = 1; r.riser = 384; r.cover = 0.35; break;
        default: r.height = 768; r.size = 4096; r.shelf = SHELF_TERRACES; r.levels = 6; break;   // terraces
    }
    SetFieldDetail( FieldPresetDetail( preset ), p );
    return true;
}

uint8_t FieldPresetDetail( uint8_t preset ) { return preset == PRESET_RIDGES ? DETAIL_COARSE : DETAIL_MEDIUM; }

void SetFieldDetail( uint8_t detail, FieldParams* p ) {
    if ( !p ) { return; }
    p->facet = detail == DETAIL_COARSE && p->step == 128 ? 256 : 0;   // the facet's corners on 16: quantum 16 / 2
    p->quantum = detail == DETAIL_FINE || p->facet ? 8 : 16;
}

uint32_t CheckField( const FieldParams& p ) {
    if ( p.step != 128 && p.step != 256 ) { return et::DIAG_STEP; }
    if ( !p.mats[0] || !p.mats[1] || !p.mats[2] ) { return et::DIAG_MATERIAL; }
    const bool facet = p.facet == 0 || ( p.facet % p.step == 0 && ( p.facet / p.step == 1 || p.facet / p.step == 2 || p.facet / p.step == 4 ) );
    if ( p.shape > FIELD_DUNES || p.shelf > SHELF_MESA || !facet || p.quantum < 1 || p.quantum > 256 ||
         p.size < FieldMinSize( p.step, p.shape ) || p.size > 65536 || p.height < 0 || p.height > 32767 ||
         !Unit( p.sharpness ) || !Unit( p.erosion ) || !Unit( p.detail ) || !Unit( p.breaks ) || !Unit( p.cover ) ||
         p.levels < 1 || p.levels > 64 || p.riser < 0 || p.riser > 8192 ||
         std::llabs( int64_t( p.base ) ) >= ( int64_t( 1 ) << 18 ) || std::llabs( int64_t( p.floor ) ) >= ( int64_t( 1 ) << 18 ) ) {
        return et::DIAG_RANGE;
    }
    return 0;
}

int32_t FieldMinSize( uint16_t step, uint8_t shape ) { return ( shape == FIELD_DUNES ? 8 : 4 ) * int32_t( step ); }

KOut GenerateField( const FieldParams& p, ETile* out ) {
    try {
        if ( !out ) { return Refused( et::DIAG_RANGE ); }
        if ( const uint32_t code = CheckField( p ) ) { return Refused( code ); }
        const Field field( p );
        ETile t{}; t.tileId = ( uint32_t( uint16_t( p.ty ) ) << 16 ) | uint16_t( p.tx );
        t.origin[0] = int32_t( p.tx ) * 1024; t.origin[1] = int32_t( p.ty ) * 1024; t.origin[2] = p.originZ;
        t.step = p.step; t.N = uint16_t( 1024 / p.step ); t.mats = { p.mats[0], p.mats[1], p.mats[2] };
        const int32_t N = t.N, V = N + 1, f = field.f, I0 = int32_t( p.tx ) * N, J0 = int32_t( p.ty ) * N;
        t.diag.resize( size_t( N ) * N ); t.colFlags.resize( size_t( N ) * N ); t.colGen.resize( size_t( N ) * N );
        t.tri.resize( size_t( 2 ) * N * N ); t.vert.resize( size_t( V ) * V ); t.nextSampleId = t.nextSpanId = 1;
        const int64_t bottom = int64_t( p.base ) - p.originZ;
        if ( bottom < INT16_MIN || bottom > INT16_MAX ) { return Refused( et::DIAG_RANGE, p.base ); }
        std::vector<Vertex> at( size_t( V ) * V ); std::vector<int32_t> level( at.size() );
        std::vector<uint32_t> bottomId( at.size() );
        for ( int32_t j = 0; j < V; ++j ) { for ( int32_t i = 0; i < V; ++i ) {
            const size_t v = size_t( j ) * V + i;
            at[v] = field.At( I0 + i, J0 + j ); level[v] = field.Level( at[v] );
            bottomId[v] = NewSampleId( &t );
            t.vert[v].push_back( ESample{ bottomId[v], 0, int16_t( i * p.step ), int16_t( j * p.step ), int16_t( bottom ), 0, 0 } );
        } }
        // a level's top at a vertex after the finish, kept once computed: with a facet, read on the facet lattice and
        // interpolated over the facet triangle of the cell (si, sj) (any cell holding the vertex gives the same value)
        std::vector<std::vector<std::pair<int32_t, int64_t>>> tops( at.size() );
        const auto corner = [&]( int32_t i, int32_t j, int32_t l ) { return field.Snap( field.Top( at[size_t( j ) * V + i], l ) ); };
        const auto cellDiag = [&]( int32_t si, int32_t sj, int32_t l ) {
            return CloserEnds( corner( si, sj, l ), corner( si + f, sj, l ), corner( si, sj + f, l ), corner( si + f, sj + f, l ),
                               ( I0 + si ) / f, ( J0 + sj ) / f );
        };
        const auto top = [&]( int32_t i, int32_t j, int32_t si, int32_t sj, int32_t l ) {
            auto& list = tops[size_t( j ) * V + i];
            for ( const auto& e : list ) { if ( e.first == l ) { return e.second; } }
            int64_t z = 0;
            if ( f == 1 ) { z = corner( i, j, l ); }
            else {
                const int64_t sw = corner( si, sj, l ), se = corner( si + f, sj, l ), nw = corner( si, sj + f, l ), ne = corner( si + f, sj + f, l );
                const int64_t u = i - si, v = j - sj;
                if ( cellDiag( si, sj, l ) == 0 ) {
                    z = v <= u ? sw + ( se - sw ) / f * u + ( ne - se ) / f * v : sw + ( ne - nw ) / f * u + ( nw - sw ) / f * v;
                } else {
                    z = u + v <= f ? sw + ( se - sw ) / f * u + ( nw - sw ) / f * v : ne + ( nw - ne ) / f * ( f - u ) + ( se - ne ) / f * ( f - v );
                }
            }
            list.emplace_back( l, z ); return z;
        };
        for ( int32_t cj = 0; cj < N; ++cj ) { for ( int32_t ci = 0; ci < N; ++ci ) {
            const uint32_t col = uint32_t( cj * N + ci );
            const size_t sw = size_t( cj ) * V + ci, se = sw + 1, nw = sw + V, ne = nw + 1;
            const int32_t si = ci - ci % f, sj = cj - cj % f;
            uint8_t dg = 0;
            if ( level[sw] == level[se] && level[se] == level[nw] && level[nw] == level[ne] ) { dg = cellDiag( si, sj, level[sw] ); }
            else {   // a wall crosses the column: the ends read on each corner's own level (a lone corner is cut off: 45 degrees)
                dg = CloserEnds( top( ci, cj, si, sj, level[sw] ), top( ci + 1, cj, si, sj, level[se] ),
                                 top( ci, cj + 1, si, sj, level[nw] ), top( ci + 1, cj + 1, si, sj, level[ne] ), I0 + ci, J0 + cj );
            }
            t.diag[col] = dg;
            for ( uint32_t tr = 0; tr < 2; ++tr ) {
                uint32_t v[3]; TriangleVertices( t.N, dg, col, tr, v );
                const int32_t l = std::min( { level[v[0]], level[v[1]], level[v[2]] } );   // the lowest: a raised form
                ESpan span{}; span.id = NewSpanId( &t ); exact::Point pt[3];
                for ( uint32_t k = 0; k < 3; ++k ) {
                    const int32_t i = int32_t( v[k] % V ), j = int32_t( v[k] / V );
                    const int64_t z = top( i, j, si, sj, l ), rel = z - p.originZ;
                    if ( rel < INT16_MIN || rel > INT16_MAX || z <= -( int64_t( 1 ) << 18 ) || z >= ( int64_t( 1 ) << 18 ) ) {
                        return Refused( et::DIAG_RANGE, z );
                    }
                    auto& list = t.vert[v[k]]; uint32_t id = 0;
                    for ( const ESample& e : list ) { if ( e.id != bottomId[v[k]] && e.z == rel ) { id = e.id; break; } }
                    if ( !id ) {
                        id = NewSampleId( &t );
                        list.push_back( ESample{ id, 0, int16_t( i * p.step ), int16_t( j * p.step ), int16_t( rel ), 0, 0 } );
                    }
                    span.smp[k] = bottomId[v[k]]; span.smp[k + 3] = id;
                    pt[k] = exact::Point{ int64_t( t.origin[0] ) + int64_t( i ) * p.step, int64_t( t.origin[1] ) + int64_t( j ) * p.step, z };
                }
                // material by slope (LF2 item 3): a top cap the AAS cannot walk takes the cliff material, as every side does
                exact::Plane key{}; int orient = 0;
                const bool walkable = exact::PlaneFromPoints( pt[0], pt[1], pt[2], &key, &orient ) == exact::OK &&
                                      et::IsFloor( key, orient, 0.6999999881f );
                span.mat[0] = walkable ? 0 : 2; span.mat[1] = 1; span.mat[2] = 2;
                t.tri[size_t( col ) * 2 + tr].push_back( span );
            }
        } }
        size_t records = t.diag.size();
        for ( auto& list : t.vert ) {
            std::sort( list.begin(), list.end(), []( const ESample& a, const ESample& b ) { return a.z != b.z ? a.z < b.z : a.id < b.id; } );
            records += list.size();
        }
        for ( const auto& list : t.tri ) { records += list.size(); }
        EditSet set{ { &t } }; std::vector<et::Diag> diags;
        if ( ValidateSet( set, &diags ) == UINT32_MAX ) { std::terminate(); }
        if ( !diags.empty() ) { return KOut{ REFUSED, { FromDiag( set, diags.front() ) }, 0 }; }
        *out = std::move( t ); return KOut{ EXACT, {}, uint32_t( records ) };
    } catch ( ... ) { std::terminate(); }
}

std::vector<uint32_t> WalkIslands( const std::vector<const et::Tile*>& tiles, int32_t maxStep,
                                   const std::atomic<bool>* cancel ) {
    try {
        const auto cancelled = [cancel] { return cancel && cancel->load( std::memory_order_relaxed ); };
        // a floor cap's three edges, each with its ends in (x, y) order and their tops (map frame: TC1 keeps them in int32)
        struct Edge { int32_t ax, ay, bx, by, za, zb; uint32_t cap; };
        std::vector<Edge> edges; uint32_t caps = 0; std::vector<uint32_t> floorCaps;
        for ( const et::Tile* t : tiles ) {
            if ( !t ) { continue; }
            if ( cancelled() ) { return {}; }
            for ( uint32_t c = 0; c < t->numCols; ++c ) {
                const et::Column& column = t->cols[c];
                if ( column.flags & et::COL_HOLE ) { continue; }
                for ( uint32_t tr = 0; tr < 2; ++tr ) {
                    if ( !column.count[tr] ) { continue; }
                    const et::Span& span = t->spans[column.first[tr] + column.count[tr] - 1];
                    exact::Point pt[3];
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const et::Sample& s = t->samples[span.sample[k + 3]];
                        pt[k] = exact::Point{ int64_t( t->origin[0] ) + s.x, int64_t( t->origin[1] ) + s.y, int64_t( t->origin[2] ) + s.z };
                    }
                    exact::Plane key{}; int orient = 0;
                    if ( exact::PlaneFromPoints( pt[0], pt[1], pt[2], &key, &orient ) != exact::OK || !et::IsFloor( key, orient, 0.6999999881f ) ) {
                        continue;
                    }
                    const uint32_t cap = caps++; floorCaps.push_back( cap );
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const exact::Point& a = pt[k]; const exact::Point& b = pt[( k + 1 ) % 3];
                        const bool ab = std::tie( a.x, a.y ) < std::tie( b.x, b.y ); const exact::Point& u = ab ? a : b; const exact::Point& v = ab ? b : a;
                        edges.push_back( Edge{ int32_t( u.x ), int32_t( u.y ), int32_t( v.x ), int32_t( v.y ), int32_t( u.z ), int32_t( v.z ), cap } );
                    }
                }
            }
        }
        if ( cancelled() ) { return {}; }
        std::sort( edges.begin(), edges.end(), []( const Edge& a, const Edge& b ) {
            return std::tie( a.ax, a.ay, a.bx, a.by, a.cap ) < std::tie( b.ax, b.ay, b.bx, b.by, b.cap ); } );
        if ( cancelled() ) { return {}; }
        std::vector<uint32_t> parent( caps ); std::iota( parent.begin(), parent.end(), 0u );
        const auto find = [&]( uint32_t x ) { while ( parent[x] != x ) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
        for ( size_t i = 0; i < edges.size(); ) {
            size_t e = i + 1;
            while ( e < edges.size() && edges[e].ax == edges[i].ax && edges[e].ay == edges[i].ay && edges[e].bx == edges[i].bx && edges[e].by == edges[i].by ) { ++e; }
            for ( size_t a = i; a < e; ++a ) { for ( size_t b = a + 1; b < e; ++b ) {
                if ( std::llabs( int64_t( edges[a].za ) - edges[b].za ) <= maxStep && std::llabs( int64_t( edges[a].zb ) - edges[b].zb ) <= maxStep ) {
                    const uint32_t ra = find( edges[a].cap ), rb = find( edges[b].cap );
                    if ( ra != rb ) { parent[std::max( ra, rb )] = std::min( ra, rb ); }
                }
            } }
            i = e;
        }
        std::vector<uint32_t> size( caps, 0 );
        for ( uint32_t cap : floorCaps ) { ++size[find( cap )]; }
        std::vector<uint32_t> sizes;
        for ( uint32_t s : size ) { if ( s ) { sizes.push_back( s ); } }
        std::sort( sizes.begin(), sizes.end(), []( uint32_t a, uint32_t b ) { return a > b; } );
        return sizes;
    } catch ( ... ) { std::terminate(); }
}

FieldReadout ReadFields( const std::vector<const et::Tile*>& tiles, bool islands, const std::atomic<bool>* cancel ) {
    try {
        const auto cancelled = [cancel] { return cancel && cancel->load( std::memory_order_relaxed ); };
        FieldReadout r; r.tiles = tiles.size(); r.zmin = INT32_MAX; r.zmax = INT32_MIN;
        // each tile's keys and top range on the workers (a pure function of the tile), merged in tile order: the same
        // readout as one thread's
        struct Part { CountedKeys keys; bool ok = false; int64_t lo = INT64_MAX, hi = INT64_MIN; };
        std::vector<Part> parts( tiles.size() );
        std::atomic<size_t> next{ 0 };
        const auto work = [&] {
            for ( size_t i = next++; i < tiles.size() && !cancelled(); i = next++ ) {
                const et::Tile* t = tiles[i]; Part& part = parts[i];
                part.ok = t && TileCountedKeys( *t, &part.keys ) == exact::OK;
                if ( !part.ok ) { continue; }
                for ( uint32_t s = 0; s < t->numSpans; ++s ) {
                    for ( uint32_t k = 3; k < 6; ++k ) {
                        const int64_t z = int64_t( t->origin[2] ) + t->samples[t->spans[s].sample[k]].z;
                        part.lo = std::min( part.lo, z ); part.hi = std::max( part.hi, z );
                    }
                }
            }
        };
        const size_t cores = std::thread::hardware_concurrency();   // one core stays free (fix round 1)
        const size_t workers = std::min<size_t>( cores > 1 ? cores - 1 : 1, ( tiles.size() + 15 ) / 16 );
        if ( workers <= 1 ) { work(); }
        else {
            std::vector<std::thread> threads;
            for ( size_t w = 0; w < workers; ++w ) { threads.emplace_back( work ); }
            for ( std::thread& thread : threads ) { thread.join(); }
        }
        if ( cancelled() ) { return r; }
        std::vector<std::pair<uint32_t, CountedKeys>> counted; bool refused = false;
        for ( size_t i = 0; i < tiles.size(); ++i ) {
            if ( !parts[i].ok ) { refused = true; continue; }
            counted.emplace_back( tiles[i]->tileId, std::move( parts[i].keys ) );
            if ( parts[i].lo <= parts[i].hi ) {
                r.zmin = int32_t( std::min<int64_t>( r.zmin, parts[i].lo ) ); r.zmax = int32_t( std::max<int64_t>( r.zmax, parts[i].hi ) );
            }
        }
        if ( cancelled() ) { return r; }
        LiveBudget budget;
        r.planes = refused || budget.AddCounted( std::move( counted ) ) != exact::OK ? SIZE_MAX : budget.UniquePlanes();
        if ( r.zmin > r.zmax ) { r.zmin = r.zmax = 0; }
        if ( islands ) { r.islands = WalkIslands( tiles, 18, cancel ); }
        return r;
    } catch ( ... ) { std::terminate(); }
}

} // namespace terrainedit
