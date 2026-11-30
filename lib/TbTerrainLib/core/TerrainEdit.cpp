#include "TerrainEdit.h"

#include <algorithm>
#include <array>
#include <exception>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

#include <exact/ExactTerrain.h>

namespace terrainedit {
namespace {
namespace et = exact::terrain;

bool Step( uint16_t step ) { return step == 64 || step == 128 || step == 256; }
bool SampleLess( const ESample& a, const ESample& b ) {
    return std::tie( a.z, a.id ) < std::tie( b.z, b.id );
}
bool SameSample( const ESample& a, const ESample& b ) {
    return a.x == b.x && a.y == b.y && a.z == b.z && a.blend == b.blend && a.flags == b.flags;
}
bool SameMaterial( const ETile& a, uint16_t ai, const ETile& b, uint16_t bi ) {
    return ai < a.mats.size() && bi < b.mats.size() && a.mats[ai] == b.mats[bi];
}
void BindPacked( const ETile& in, Packed* p ) {
    p->view = et::Tile{ in.tileId, { in.origin[0], in.origin[1], in.origin[2] }, in.step, 0, 0, 0, 0,
        nullptr, nullptr, nullptr, nullptr, nullptr };
    RebindPacked( p );
}

} // namespace

exact::Status Unpack( const exact::terrain::Tile& in, ETile* out ) {
    if ( !out || !Step( in.step ) || 1024 % in.step != 0 ) { return exact::BADINPUT; }
    const uint32_t n = 1024 / in.step;
    if ( in.numCols != n * n || !in.cols || ( in.numSpans && !in.spans ) ||
        ( in.numSamples && !in.samples ) || ( in.numMaterials && !in.materials ) ) { return exact::BADINPUT; }
    try {
        ETile t{}; t.tileId = in.tileId; std::copy( in.origin, in.origin + 3, t.origin );
        t.step = in.step; t.N = uint16_t( n ); t.nextSpanId = t.nextSampleId = 1;
        t.diag.resize( in.numCols ); t.colFlags.resize( in.numCols ); t.colGen.resize( in.numCols );
        t.tri.resize( 2 * in.numCols ); t.vert.resize( ( n + 1 ) * ( n + 1 ) );
        for ( uint32_t i = 0; i < in.numMaterials; ++i ) {
            if ( !in.materials[i] ) { return exact::BADINPUT; }
            t.mats.emplace_back( in.materials[i], exact::terrain::detail::MaterialTokenLength( in.materials[i] ) );
        }
        std::set<uint32_t> sampleIds, spanIds;
        uint32_t maxSample = 0, maxSpan = 0;
        for ( uint32_t i = 0; i < in.numSamples; ++i ) {
            const et::Sample& v = in.samples[i];
            if ( !v.id || !sampleIds.insert( v.id ).second ) { return exact::BADINPUT; }
            const int32_t x = et::detail::I4VertexCoord( v.x, in.step, int32_t( n ) );
            const int32_t y = et::detail::I4VertexCoord( v.y, in.step, int32_t( n ) );
            if ( x < 0 || y < 0 || x > int32_t( n ) || y > int32_t( n ) ) { return exact::BADINPUT; }
            t.vert[uint32_t( y ) * ( n + 1 ) + uint32_t( x )].push_back(
                ESample{ v.id, v.generation, v.x, v.y, v.z, v.blend, v.flags } );
            maxSample = std::max( maxSample, v.id );
        }
        uint32_t prefix = 0;
        for ( uint32_t ci = 0; ci < in.numCols; ++ci ) {
            const et::Column& c = in.cols[ci]; t.diag[ci] = c.diagonal; t.colFlags[ci] = c.flags; t.colGen[ci] = c.generation;
            for ( uint32_t tr = 0; tr < 2; ++tr ) {
                if ( c.first[tr] != prefix || c.count[tr] > in.numSpans - std::min( prefix, in.numSpans ) ) { return exact::BADINPUT; }
                for ( uint32_t k = 0; k < c.count[tr]; ++k ) {
                    const et::Span& s = in.spans[prefix + k];
                    if ( !s.id || !spanIds.insert( s.id ).second ) { return exact::BADINPUT; }
                    ESpan e{}; e.id = s.id; e.gen = s.generation; e.flags = s.flags; e.lotag = s.lotag; e.hitag = s.hitag;
                    for ( uint32_t v = 0; v < 6; ++v ) {
                        if ( s.sample[v] >= in.numSamples ) { return exact::BADINPUT; }
                        e.smp[v] = in.samples[s.sample[v]].id;
                    }
                    std::copy( s.material, s.material + 3, e.mat ); t.tri[ci * 2 + tr].push_back( e );
                    maxSpan = std::max( maxSpan, s.id );
                }
                prefix += c.count[tr];
            }
        }
        if ( prefix != in.numSpans ) { return exact::BADINPUT; }
        for ( auto& v : t.vert ) { std::sort( v.begin(), v.end(), SampleLess ); }
        t.nextSampleId = maxSample + 1; t.nextSpanId = maxSpan + 1;
        *out = std::move( t ); return exact::OK;
    } catch ( ... ) { return exact::CAPACITY; }
}

exact::Status Pack( const ETile& in, Packed* out ) {
    if ( !out || !Step( in.step ) || in.N != 1024 / in.step || in.mats.empty() ) { return exact::BADINPUT; }
    const size_t nc = size_t( in.N ) * in.N;
    if ( in.diag.size() != nc || in.colFlags.size() != nc || in.colGen.size() != nc ||
        in.tri.size() != nc * 2 || in.vert.size() != size_t( in.N + 1 ) * ( in.N + 1 ) ) { return exact::BADINPUT; }
    try {
        Packed p{}; std::map<uint32_t, const ESample*> samples;
        for ( const auto& list : in.vert ) { for ( const ESample& v : list ) {
            if ( !v.id || !samples.emplace( v.id, &v ).second ) { return exact::BADINPUT; }
        } }
        std::set<uint32_t> referenced, spanIds; std::vector<bool> used( in.mats.size(), false );
        size_t numSpans = 0;
        for ( const auto& list : in.tri ) {
            if ( list.size() > 255 || numSpans + list.size() > UINT16_MAX ) { return exact::BADINPUT; }
            numSpans += list.size();
            for ( const ESpan& s : list ) {
                if ( !s.id || !spanIds.insert( s.id ).second ) { return exact::BADINPUT; }
                for ( uint32_t id : s.smp ) {
                    if ( samples.find( id ) == samples.end() ) { return exact::BADINPUT; }
                    referenced.insert( id );
                }
                for ( uint16_t m : s.mat ) { if ( m >= in.mats.size() ) { return exact::BADINPUT; } used[m] = true; }
            }
        }
        if ( referenced.size() > UINT16_MAX ) { return exact::BADINPUT; }
        if ( numSpans == 0 ) { used[0] = true; }
        std::vector<uint16_t> materialMap( in.mats.size(), 0 );
        for ( size_t i = 0; i < in.mats.size(); ++i ) { if ( used[i] ) {
            if ( p.mats.size() == UINT16_MAX ) { return exact::BADINPUT; }
            materialMap[i] = uint16_t( p.mats.size() ); p.mats.push_back( in.mats[i] );
        } }
        char name[40]; et::detail::RowName( in.tileId, name ); p.name = name;
        std::map<uint32_t, uint16_t> sampleMap;
        for ( const auto& list : in.vert ) {
            std::vector<ESample> sorted;
            for ( const ESample& v : list ) { if ( referenced.count( v.id ) ) { sorted.push_back( v ); } }
            std::sort( sorted.begin(), sorted.end(), SampleLess );
            for ( const ESample& v : sorted ) {
                sampleMap.emplace( v.id, uint16_t( p.samples.size() ) );
                p.samples.push_back( et::Sample{ v.id, v.gen, v.x, v.y, v.z, v.blend, v.flags } );
            }
        }
        p.cols.resize( nc ); p.spans.reserve( numSpans );
        for ( size_t ci = 0; ci < nc; ++ci ) {
            et::Column& c = p.cols[ci]; c.diagonal = in.diag[ci]; c.flags = in.colFlags[ci]; c.generation = in.colGen[ci]; c.reserved = 0;
            for ( uint32_t tr = 0; tr < 2; ++tr ) {
                const auto& list = in.tri[ci * 2 + tr]; c.first[tr] = uint16_t( p.spans.size() ); c.count[tr] = uint8_t( list.size() );
                for ( const ESpan& s : list ) {
                    et::Span e{}; e.id = s.id; e.generation = s.gen; e.flags = s.flags; e.lotag = s.lotag; e.hitag = s.hitag;
                    for ( uint32_t k = 0; k < 6; ++k ) { e.sample[k] = sampleMap.find( s.smp[k] )->second; }
                    for ( uint32_t k = 0; k < 3; ++k ) { e.material[k] = materialMap[s.mat[k]]; }
                    p.spans.push_back( e );
                }
            }
        }
        BindPacked( in, &p ); *out = std::move( p ); RebindPacked( out ); return exact::OK;   // the move relocates name's buffer
    } catch ( ... ) { return exact::CAPACITY; }
}
Packed::Packed( const Packed& o ) : cols( o.cols ), spans( o.spans ), samples( o.samples ), mats( o.mats ), matPtrs( o.matPtrs ),
    name( o.name ), view( o.view ) { RebindPacked( this ); }
Packed::Packed( Packed&& o ) noexcept : cols( std::move( o.cols ) ), spans( std::move( o.spans ) ), samples( std::move( o.samples ) ),
    mats( std::move( o.mats ) ), matPtrs( std::move( o.matPtrs ) ), name( std::move( o.name ) ), view( o.view ) { RebindPacked( this ); }
Packed& Packed::operator=( const Packed& o ) {
    if ( this != &o ) { Packed copy( o ); *this = std::move( copy ); }
    return *this;
}
Packed& Packed::operator=( Packed&& o ) noexcept {
    if ( this != &o ) {
        cols = std::move( o.cols ); spans = std::move( o.spans ); samples = std::move( o.samples ); mats = std::move( o.mats );
        matPtrs = std::move( o.matPtrs ); name = std::move( o.name ); view = o.view; RebindPacked( this );
    }
    return *this;
}
// matPtrs already has mats.size() entries after a copy or move, so the resize below never allocates there (noexcept holds).
void RebindPacked( Packed* p ) {
    if ( !p ) { return; }
    p->matPtrs.resize( p->mats.size() );
    for ( size_t i = 0; i < p->mats.size(); ++i ) { p->matPtrs[i] = p->mats[i].c_str(); }
    p->view.numMaterials = uint16_t( p->matPtrs.size() ); p->view.materials = p->matPtrs.data();
    p->view.numCols = uint32_t( p->cols.size() ); p->view.numSpans = uint32_t( p->spans.size() );
    p->view.numSamples = uint32_t( p->samples.size() );
    p->view.cols = p->cols.data(); p->view.spans = p->spans.data(); p->view.samples = p->samples.data();
    p->view.name = p->name.c_str();
}
void BuildSampleIndex( const ETile& t, SampleIndex* out ) {
    if ( !out ) { return; }
    std::vector<std::array<uint32_t, 3>> rows;
    for ( uint32_t v = 0; v < t.vert.size(); ++v ) { for ( uint32_t p = 0; p < t.vert[v].size(); ++p ) { rows.push_back( { t.vert[v][p].id, v, p } ); } }
    std::sort( rows.begin(), rows.end() );
    out->id.resize( rows.size() ); out->vertex.resize( rows.size() ); out->pos.resize( rows.size() );
    for ( size_t i = 0; i < rows.size(); ++i ) { out->id[i] = rows[i][0]; out->vertex[i] = rows[i][1]; out->pos[i] = rows[i][2]; }
}
bool FindSample( const SampleIndex& x, uint32_t sampleId, uint32_t* vertex, uint32_t* pos ) {
    const auto it = std::lower_bound( x.id.begin(), x.id.end(), sampleId );
    if ( it == x.id.end() || *it != sampleId ) { return false; }
    const size_t i = size_t( it - x.id.begin() );
    if ( vertex ) { *vertex = x.vertex[i]; } if ( pos ) { *pos = x.pos[i]; }
    return true;
}

uint32_t Stamp( const ETile& before, ETile* after, uint32_t strokeId ) {
    if ( !after ) { return 0; }
    try {
        std::map<uint32_t, const ESample*> oldSamples;
        std::map<uint32_t, const ESpan*> oldSpans;
        std::set<uint32_t> referenced, changedSamples;
        for ( const auto& list : before.vert ) { for ( const ESample& v : list ) { oldSamples.emplace( v.id, &v ); } }
        for ( const auto& list : before.tri ) { for ( const ESpan& s : list ) { oldSpans.emplace( s.id, &s ); } }
        for ( const auto& list : after->tri ) { for ( const ESpan& s : list ) { referenced.insert( s.smp, s.smp + 6 ); } }
        std::vector<std::pair<uint32_t*, uint32_t>> writes; uint32_t count = 0;
        for ( auto& list : after->vert ) { for ( ESample& v : list ) {
            if ( !referenced.count( v.id ) ) { continue; }
            const auto old = oldSamples.find( v.id );
            const bool changed = old == oldSamples.end() || !SameSample( *old->second, v );
            if ( changed ) { changedSamples.insert( v.id ); ++count; }
            writes.emplace_back( &v.gen, changed ? strokeId : old->second->gen );
        } }
        for ( auto& list : after->tri ) { for ( ESpan& s : list ) {
            const auto old = oldSpans.find( s.id ); bool changed = old == oldSpans.end();
            if ( !changed ) {
                const ESpan& b = *old->second;
                changed = s.flags != b.flags || s.lotag != b.lotag || s.hitag != b.hitag;
                for ( uint32_t k = 0; k < 6; ++k ) { changed = changed || s.smp[k] != b.smp[k]; }
                for ( uint32_t k = 0; k < 3; ++k ) { changed = changed || !SameMaterial( before, b.mat[k], *after, s.mat[k] ); }
            }
            for ( uint32_t id : s.smp ) { changed = changed || changedSamples.count( id ) != 0; }
            if ( changed ) { ++count; }
            writes.emplace_back( &s.gen, changed ? strokeId : old->second->gen );
        } }
        for ( size_t c = 0; c < after->diag.size(); ++c ) {
            bool changed = before.diag.size() != after->diag.size() || c >= before.colFlags.size() || c >= before.colGen.size() ||
                c * 2 + 1 >= before.tri.size();
            if ( !changed ) {
                changed = before.diag[c] != after->diag[c] || before.colFlags[c] != after->colFlags[c];
                for ( uint32_t tr = 0; tr < 2; ++tr ) { changed = changed || before.tri[c * 2 + tr].size() != after->tri[c * 2 + tr].size(); }
            }
            if ( changed ) { ++count; }
            writes.emplace_back( &after->colGen[c], changed ? strokeId : before.colGen[c] );
        }
        for ( const auto& w : writes ) { *w.first = w.second; }
        return count;
    } catch ( ... ) { std::terminate(); }
}

uint32_t NewSpanId( ETile* t ) { return t->nextSpanId++; }
uint32_t NewSampleId( ETile* t ) { return t->nextSampleId++; }

void TriangleVertices( uint16_t N, uint8_t diagonal, uint32_t column, uint32_t tri, uint32_t v[3] ) {
    if ( !N ) { v[0] = v[1] = v[2] = 0; return; }
    const uint32_t sw = ( column / N ) * ( N + 1 ) + column % N;
    if ( tri == 0 ) { v[0] = sw; v[1] = sw + 1; v[2] = sw + N + 1 + ( diagonal == 0 ); }
    else { v[0] = sw + ( diagonal != 0 ); v[1] = sw + N + 2; v[2] = sw + N + 1; }
}
bool FindSample( const ETile& t, uint32_t sampleId, uint32_t* vertex, uint32_t* pos ) {
    for ( uint32_t i = 0; i < t.vert.size(); ++i ) { for ( uint32_t j = 0; j < t.vert[i].size(); ++j ) {
        if ( t.vert[i][j].id == sampleId ) { if ( vertex ) { *vertex = i; } if ( pos ) { *pos = j; } return true; }
    } }
    return false;
}
bool FindSpan( const ETile& t, uint32_t spanId, uint32_t* triIndex, uint32_t* pos ) {
    for ( uint32_t i = 0; i < t.tri.size(); ++i ) { for ( uint32_t j = 0; j < t.tri[i].size(); ++j ) {
        if ( t.tri[i][j].id == spanId ) { if ( triIndex ) { *triIndex = i; } if ( pos ) { *pos = j; } return true; }
    } }
    return false;
}

void BuildClasses( const EditSet& s, Classes* out ) {
    if ( !out ) { return; }
    try {
        struct Item { int64_t y, x, z; uint32_t rank; uint16_t tile; uint32_t id; };
        std::vector<Item> items; Classes c; size_t slots = 0;
        if ( s.tiles.size() > size_t( UINT16_MAX ) + 1 ) { std::terminate(); }
        for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) {
            const ETile& t = *s.tiles[ti];
            if ( t.nextSampleId > c.classOf.max_size() - slots ) { std::terminate(); }
            slots += t.nextSampleId;
            const size_t start = items.size();
            for ( const auto& list : t.vert ) { for ( const ESample& v : list ) {
                if ( v.id >= t.nextSampleId ) { std::terminate(); }
                items.push_back( Item{ int64_t( t.origin[1] ) + v.y, int64_t( t.origin[0] ) + v.x,
                    int64_t( t.origin[2] ) + v.z, 0, uint16_t( ti ), v.id } );
            } }
            std::sort( items.begin() + start, items.end(), []( const Item& a, const Item& b ) {
                return std::tie( a.y, a.x, a.z, a.id ) < std::tie( b.y, b.x, b.z, b.id );
            } );
            for ( size_t i = start + 1; i < items.size(); ++i ) {
                const Item& p = items[i - 1]; Item& v = items[i];
                if ( std::tie( p.y, p.x, p.z ) == std::tie( v.y, v.x, v.z ) ) { v.rank = p.rank + 1; }
            }
        }
        std::sort( items.begin(), items.end(), []( const Item& a, const Item& b ) {
            return std::tie( a.y, a.x, a.z, a.rank, a.tile ) < std::tie( b.y, b.x, b.z, b.rank, b.tile );
        } );
        c.classOf.assign( slots, NO_CLASS ); std::vector<size_t> offsets( s.tiles.size() ); size_t offset = 0;
        for ( size_t ti = 0; ti < s.tiles.size(); ++ti ) { offsets[ti] = offset; offset += s.tiles[ti]->nextSampleId; }
        for ( size_t i = 0; i < items.size(); ++i ) {
            const Item& v = items[i];
            if ( i == 0 || std::tie( v.y, v.x, v.z, v.rank ) !=
                std::tie( items[i - 1].y, items[i - 1].x, items[i - 1].z, items[i - 1].rank ) ) {
                if ( c.first.size() == UINT32_MAX || c.members.size() > UINT32_MAX ) { std::terminate(); }
                c.first.push_back( uint32_t( c.members.size() ) );
            }
            c.classOf[offsets[v.tile] + v.id] = uint32_t( c.first.size() - 1 );
            c.members.push_back( SRef{ v.tile, v.id } );
        }
        if ( c.members.size() > UINT32_MAX ) { std::terminate(); }
        c.first.push_back( uint32_t( c.members.size() ) ); *out = std::move( c );
    } catch ( ... ) { std::terminate(); }
}
uint32_t ClassOfSample( const EditSet& s, const Classes& c, uint16_t tile, uint32_t sampleId ) {
    if ( tile >= s.tiles.size() || !s.tiles[tile] || sampleId >= s.tiles[tile]->nextSampleId ) { return NO_CLASS; }
    size_t slot = sampleId;
    for ( uint32_t i = 0; i < tile; ++i ) {
        if ( !s.tiles[i] || s.tiles[i]->nextSampleId > std::numeric_limits<size_t>::max() - slot ) { return NO_CLASS; }
        slot += s.tiles[i]->nextSampleId;
    }
    return slot < c.classOf.size() ? c.classOf[slot] : NO_CLASS;
}
uint32_t NumClasses( const Classes& c ) { return c.first.empty() ? 0 : uint32_t( c.first.size() - 1 ); }
void SheetNeighbours( const EditSet& s, const Classes& c, uint32_t cls, bool bottom, std::vector<uint32_t>* out ) {
    if ( !out ) { return; }
    try {
        std::vector<uint32_t> result;
        if ( cls < NumClasses( c ) ) {
            const uint32_t role = bottom ? 0 : 3;
            for ( uint32_t i = c.first[cls]; i < c.first[cls + 1]; ++i ) {
                const SRef& ref = c.members[i];
                if ( ref.tile >= s.tiles.size() ) { continue; }
                for ( const auto& list : s.tiles[ref.tile]->tri ) { for ( const ESpan& span : list ) {
                    bool uses = false;
                    for ( uint32_t k = 0; k < 3; ++k ) { uses = uses || span.smp[role + k] == ref.sampleId; }
                    if ( !uses ) { continue; }
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const uint32_t other = ClassOfSample( s, c, ref.tile, span.smp[role + k] );
                        if ( other != NO_CLASS && other != cls ) { result.push_back( other ); }
                    }
                } }
            }
        }
        std::sort( result.begin(), result.end() ); result.erase( std::unique( result.begin(), result.end() ), result.end() );
        *out = std::move( result );
    } catch ( ... ) { std::terminate(); }
}

const char* CodeWord( uint32_t code ) {
    // The frozen revision puts the extended words in T0's public DiagWord.
    if ( code <= et::DIAG_DECODE ) { return et::DiagWord( code ); }
    switch ( code ) {
        case K_ADJACENT: return "adjacent";
        case K_PINNED: return "pinned";
        case K_EMPTY: return "empty";
        case K_APPROX: return "approx";
        case K_APPROX_OFFERED: return "approxOffered";
        case K_APPROX_ACCEPTED: return "approxAccepted";
        case K_APPROX_DECLINED: return "approxDeclined";
        default: return "unknown";
    }
}
KDiag FromDiag( const EditSet& s, const exact::terrain::Diag& d ) {
    KDiag k{ d.code, UINT16_MAX, UINT32_MAX, UINT8_MAX, d.spanId, d.sampleId, d.a, d.b };
    for ( size_t i = 0; i < s.tiles.size() && i <= UINT16_MAX; ++i ) {
        if ( !s.tiles[i] || s.tiles[i]->tileId != d.tileId ) { continue; }
        k.tile = uint16_t( i ); uint32_t tri = 0;
        if ( d.spanId && FindSpan( *s.tiles[i], d.spanId, &tri, nullptr ) ) {
            k.column = tri / 2; k.tri = uint8_t( tri % 2 );
        } else if ( !d.sampleId && ( d.code == et::DIAG_CANONICAL || d.code == et::DIAG_ORIENT ||
            d.code == et::DIAG_NONCONFORMING ) &&
            d.a >= 0 && uint32_t( d.a ) < s.tiles[i]->diag.size() && d.b >= 0 && d.b < 2 ) {
            k.column = uint32_t( d.a ); k.tri = uint8_t( d.b );
        }
        break;
    }
    return k;
}
uint32_t ValidateSet( const EditSet& s, std::vector<exact::terrain::Diag>* out ) {
    if ( !out ) { return UINT32_MAX; }
    try {
        std::vector<Packed> packed( s.tiles.size() ); std::vector<et::Tile> views;
        std::vector<et::Diag> result;
        for ( size_t i = 0; i < s.tiles.size(); ++i ) {
            if ( !s.tiles[i] || Pack( *s.tiles[i], &packed[i] ) != exact::OK ) {
                result.push_back( et::Diag{ et::DIAG_CANONICAL, s.tiles[i] ? s.tiles[i]->tileId : 0, 0, 0, 0, 0, 0 } );
            } else { views.push_back( packed[i].view ); }
        }
        if ( views.size() > UINT32_MAX ) { return UINT32_MAX; }
        const auto validate = []( const std::vector<et::Tile>& group, const et::FoldParams& p ) {
            std::vector<et::Diag> diags( 64 );
            uint32_t count = et::Validate( group.data(), uint32_t( group.size() ), p, diags.data(), uint32_t( diags.size() ) );
            while ( count > diags.size() ) {
                diags.resize( count );
                count = et::Validate( group.data(), uint32_t( group.size() ), p, diags.data(), uint32_t( diags.size() ) );
            }
            diags.resize( count ); return diags;
        };
        // Plain map only (A1): every tile packed and validated together in the document frame.
        const auto diags = validate( views, et::FoldParams{ 0 } );
        result.insert( result.end(), diags.begin(), diags.end() );
        if ( result.size() > UINT32_MAX ) { return UINT32_MAX; }
        const uint32_t count = uint32_t( result.size() ); *out = std::move( result ); return count;
    } catch ( ... ) { return UINT32_MAX; }
}
uint32_t FreshDiags( const EditSet& before, const EditSet& after, const std::vector<bool>& changed,
                     std::vector<exact::terrain::Diag>* fresh ) {
    if ( !fresh || before.tiles.size() != after.tiles.size() || changed.size() != before.tiles.size() ) { return UINT32_MAX; }
    try {
        // the changed tiles' (TX, TY) and their eight neighbours'
        std::set<std::pair<int32_t, int32_t>> near;
        const auto coord = []( uint32_t value ) { return value < 32768u ? int32_t( value ) : int32_t( value ) - 65536; };
        for ( size_t i = 0; i < changed.size(); ++i ) {
            if ( !changed[i] || !before.tiles[i] ) { continue; }
            const int32_t tx = coord( before.tiles[i]->tileId & 65535u ), ty = coord( before.tiles[i]->tileId >> 16 );
            for ( int32_t dy = -1; dy <= 1; ++dy ) { for ( int32_t dx = -1; dx <= 1; ++dx ) { near.insert( { tx + dx, ty + dy } ); } }
        }
        EditSet in, out;
        for ( size_t i = 0; i < changed.size(); ++i ) {
            const ETile* t = before.tiles[i];
            if ( changed[i] || ( t && near.count( { coord( t->tileId & 65535u ), coord( t->tileId >> 16 ) } ) ) ) {
                in.tiles.push_back( before.tiles[i] ); out.tiles.push_back( after.tiles[i] );
            }
        }
        std::vector<et::Diag> diagsIn, diagsOut;
        if ( ValidateSet( in, &diagsIn ) == UINT32_MAX || ValidateSet( out, &diagsOut ) == UINT32_MAX ) { return UINT32_MAX; }
        NewDiags( diagsIn, diagsOut, fresh );
        return uint32_t( fresh->size() );
    } catch ( ... ) { return UINT32_MAX; }
}
void NewDiags( const std::vector<exact::terrain::Diag>& before, const std::vector<exact::terrain::Diag>& after,
               std::vector<exact::terrain::Diag>* fresh ) {
    if ( !fresh ) { return; }
    try {
        using Key = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>;
        std::map<Key, size_t> counts; std::vector<et::Diag> result;
        for ( const et::Diag& d : before ) { ++counts[Key{ d.code, d.tileId, d.spanId, d.sampleId }]; }
        for ( const et::Diag& d : after ) {
            size_t& count = counts[Key{ d.code, d.tileId, d.spanId, d.sampleId }];
            if ( count ) { --count; } else { result.push_back( d ); }
        }
        *fresh = std::move( result );
    } catch ( ... ) { std::terminate(); }
}

const char* StrokeKindWord( uint8_t kind ) {
    static constexpr const char* names[] = { "raise", "lower", "smooth", "add", "carve", "pinch", "paint", "fit", "snap", "displace", "detach", "autofit" };
    return kind < SK_COUNT ? names[kind] : "unknown";
}
bool IsPromptedKind( uint8_t kind ) {
    return kind == SK_ADD || kind == SK_CARVE || kind == SK_PINCH || kind == SK_DISPLACE || kind == SK_DETACH || kind == SK_SNAP;
}
void CountOutcome( RefusalCounts* rc, uint8_t kind, const KOut& k, uint8_t answer ) {
    if ( !rc || kind >= SK_COUNT ) { return; }
    const auto add = [rc, kind]( uint32_t code ) {
        if ( code < K_CODE_COUNT && rc->n[kind][code] != UINT32_MAX ) { ++rc->n[kind][code]; }
    };
    if ( k.outcome == REFUSED ) { add( k.diags.empty() ? K_EMPTY : k.diags[0].code ); }
    else if ( k.outcome == APPROXIMATED ) {
        if ( !IsPromptedKind( kind ) ) { add( K_APPROX ); }
        else {
            add( K_APPROX_OFFERED );
            if ( answer == ANSWER_ACCEPT ) { add( K_APPROX_ACCEPTED ); }
            else if ( answer == ANSWER_DECLINE ) { add( K_APPROX_DECLINED ); }
        }
    }
}
bool CapHasDisplacedVertex( const ETile& t, uint32_t triIndex, uint32_t pos, bool bottom ) {
    if ( triIndex >= t.tri.size() || pos >= t.tri[triIndex].size() || triIndex / 2 >= t.diag.size() || !t.N ) { return false; }
    uint32_t vertices[3]; TriangleVertices( t.N, t.diag[triIndex / 2], triIndex / 2, triIndex % 2, vertices );
    const ESpan& span = t.tri[triIndex][pos];
    for ( uint32_t k = 0; k < 3; ++k ) {
        uint32_t vertex = 0, at = 0;
        if ( !FindSample( t, span.smp[k + ( bottom ? 0 : 3 )], &vertex, &at ) ) { continue; }
        const ESample& sample = t.vert[vertex][at];
        if ( int64_t( sample.x ) != int64_t( vertices[k] % ( t.N + 1 ) ) * t.step ||
            int64_t( sample.y ) != int64_t( vertices[k] / ( t.N + 1 ) ) * t.step ) { return true; }
    }
    return false;
}
} // namespace terrainedit
