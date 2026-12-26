/*
===========================================================================
Sink Render Bridge (SRB) - Public C99 External App Interface
Zero engine/Vulkan/DX12/Qt dependencies.
===========================================================================
*/
#ifndef SINK_RENDER_BRIDGE_H
#define SINK_RENDER_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SRB_API_VERSION 1u

typedef struct srb_context_s srb_context_t;
typedef uint64_t srb_handle_t; /* 0 = invalid */

typedef enum srb_result_e {
	SRB_OK                   =  0,
	SRB_ERR_VERSION_MISMATCH = -1,
	SRB_ERR_INVALID_ARG      = -2,
	SRB_ERR_NOT_FOUND        = -3,
	SRB_ERR_GPU_ERROR        = -4,
	SRB_ERR_DISCONNECTED     = -5,
	SRB_ERR_TIMEOUT          = -6,
	SRB_ERR_SPAWN_FAILED     = -7,
	SRB_ERR_OUT_OF_MEMORY      = -8,
	SRB_ERR_INTERNAL           = -9,
	SRB_ERR_UNSUPPORTED_ENGINE = -10
} srb_result_t;

typedef struct srb_kv_s {
	const char* key;
	const char* value;
} srb_kv_t;

typedef struct srb_dict_s {
	const srb_kv_t* pairs;
	uint32_t        count;
} srb_dict_t;

typedef enum srb_vertex_flags_e {
	SRB_VFLAG_HAS_NORMAL  = 1u << 0,
	SRB_VFLAG_HAS_TANGENT = 1u << 1,
	SRB_VFLAG_HAS_COLOR   = 1u << 2,
	SRB_VFLAG_TEXEL_UV    = 1u << 3 /* uv[] holds texel coordinates; bridge divides by material editor image dimensions */
} srb_vertex_flags_t;

typedef struct srb_vertex_s {
	float   pos[3];
	float   uv[2];
	float   normal[3];
	float   tangent[4]; /* xyz + bitangent sign w in {-1, +1} */
	uint8_t color[4];
} srb_vertex_t;

typedef struct srb_surface_desc_s {
	const char*         material_name;
	const srb_vertex_t* verts;
	uint32_t            num_verts;
	const uint32_t*     indices;
	uint32_t            num_indices;
	uint32_t            vertex_flags; /* bitmask of srb_vertex_flags_t */
} srb_surface_desc_t;

typedef enum srb_object_kind_e {
	SRB_OBJ_ENTITY    = 1, /* props, func_static, func_emitter, sprites, beams */
	SRB_OBJ_LIGHT     = 2, /* light + unified emitter + bloom_style */
	SRB_OBJ_FX        = 3, /* func_fx / standalone idDeclFX runner */
	SRB_OBJ_FX_VOLUME = 4, /* fx_volume */
	SRB_OBJ_MEDIA_VOL = 5, /* func_mediavolume */
	SRB_OBJ_ENV_PROBE = 6  /* env_probe */
} srb_object_kind_t;

typedef enum srb_decl_type_e {
	SRB_DECL_MATERIAL  = 1,
	SRB_DECL_FX        = 2,
	SRB_DECL_PARTICLE  = 3,
	SRB_DECL_SKIN      = 4,
	SRB_DECL_ENTITYDEF = 5
} srb_decl_type_t;

typedef struct srb_init_desc_s {
	uint32_t    api_version;     /* must be SRB_API_VERSION */
	const char* engine_exe_path; /* path to RBDoom3BFG.exe / Sink.exe */
	const char* basepath;        /* fs_basepath (optional if engine dir is basepath) */
	const char* fs_game;         /* mod folder name (optional) */
	const char* extra_args;      /* additional CLI flags e.g. "+set fs_savepath ..." (optional) */
	uint32_t    width;           /* initial framebuffer width (clamped >= 16) */
	uint32_t    height;          /* initial framebuffer height (clamped >= 16) */
	uint32_t    timeout_ms;      /* connect/init timeout in ms (0 = default 30000) */
} srb_init_desc_t;

/* Matches Doom 3 / Sink rdflags subset relevant to external preview */
typedef enum srb_rdflags_e {
	SRB_RDF_MAINVIEW  = 1u << 0,
	SRB_RDF_NOSHADOWS = 1u << 1,
	SRB_RDF_NOAMBIENT = 1u << 2,
	SRB_RDF_NOFOG     = 1u << 3
} srb_rdflags_t;

typedef struct srb_camera_s {
	float    origin[3];
	float    forward[3];      /* viewaxis[0] */
	float    left[3];         /* viewaxis[1] = -right */
	float    up[3];           /* viewaxis[2] */
	float    fov_x_deg;       /* full horizontal FOV in degrees */
	float    fov_y_deg;       /* full vertical FOV in degrees */
	float    z_near;          /* <= 0 uses current r_znear (bridge default 1.0) */
	float    exposure_stops;
	uint32_t time_ms;         /* drives shaders, particles, FX, animated lights */
	uint32_t rdflags;         /* srb_rdflags_t (0 defaults to SRB_RDF_MAINVIEW) */
	float    global_parms[8]; /* renderView_t::shaderParms[0..7] */
} srb_camera_t;

typedef enum srb_frame_flags_e {
	SRB_FRAME_WANT_DEPTH = 1u << 0
} srb_frame_flags_t;

typedef struct srb_frame_desc_s {
	uint32_t    width;
	uint32_t    height;
	uint32_t    color_pitch;   /* bytes per row, RGBA8_UNORM sRGB-encoded */
	uint32_t    depth_pitch;   /* bytes per row, R32_FLOAT */
	const void* color_ptr;     /* mapped SHM pointer valid until next srb_render_frame/srb_resize/srb_destroy */
	const void* depth_ptr;     /* NULL if depth not requested or unavailable */
	float       effective_z_near;
	float       jitter_px[2];
	uint32_t    reversed_z;    /* 1 = reversed-Z (zNear/d_eye, 0=inf), 0 = forward-Z */
	uint32_t    top_down;      /* 1 = row 0 is top of viewport */
	uint64_t    frame_seq;
	uint32_t    gpu_time_us;
	uint32_t    num_lights;
	uint32_t    num_draws;
	/* Reserved Phase 2 Win32 GPU zero-copy interop handles (NULL in SHM mode) */
	void*       shared_color_nt_handle;
	void*       shared_depth_nt_handle;
	uint64_t    shared_color_alloc_size;
	uint64_t    shared_depth_alloc_size;
} srb_frame_desc_t;

typedef struct srb_fx_volume_live_spec_s {
	uint32_t enabled;
	float    opacity;
	int32_t  blend_mode;       /* 0=add, 1=subtract, 2=overlay, 3=addsub, 4=alpha */
	float    depth_feather;
	float    edge_feather;
	uint32_t billboard;
	float    sprite_size;
	float    bottom_size;
	float    top_size;
	uint32_t top_warps_bottom;
	float    color[4];
	float    emissive_scale;
} srb_fx_volume_live_spec_t;

typedef struct srb_probe_info_s {
	uint32_t api_version;
	uint32_t wire_version;
	int      supported;
} srb_probe_info_t;

typedef struct srb_discovery_s {
	char             exe_path[1024];
	srb_probe_info_t probe;
} srb_discovery_t;

/* Discovery & capability probe (zero-spawn, reads engine capability marker directly) */
srb_result_t srb_probe_executable( const char* exe_path, srb_probe_info_t* out_info );
srb_result_t srb_discover_engine( const char* game_dir, srb_discovery_t* out_result );

/* Lifecycle */
srb_result_t srb_create( const srb_init_desc_t* desc, srb_context_t** out_ctx );
void         srb_destroy( srb_context_t* ctx );
int          srb_is_connected( const srb_context_t* ctx );
const char*  srb_get_last_error( const srb_context_t* ctx ); /* ctx may be NULL after failed srb_create/probe/discover */
const char*  srb_get_gpu_name( const srb_context_t* ctx );

/* Viewport */
srb_result_t srb_resize( srb_context_t* ctx, uint32_t width, uint32_t height );

/* World & dynamic mesh/object management */
srb_result_t srb_world_clear( srb_context_t* ctx, const char* scene_name );
srb_result_t srb_worldspawn_set( srb_context_t* ctx, const srb_dict_t* args );

srb_result_t srb_mesh_upsert(
	srb_context_t*            ctx,
	srb_handle_t              id,
	const srb_surface_desc_t* surfs,
	uint32_t                  num_surfs,
	const float               origin[3],   /* NULL = (0,0,0) */
	const float               axis3x3[9],  /* NULL = identity */
	uint32_t                  flags );
srb_result_t srb_mesh_destroy( srb_context_t* ctx, srb_handle_t id );

srb_result_t srb_object_upsert(
	srb_context_t*    ctx,
	srb_handle_t      id,
	srb_object_kind_t kind,
	const srb_dict_t* spawnargs,
	const float*      opt_local_bounds6 ); /* optional [minX,minY,minZ,maxX,maxY,maxZ] in entity-local space */
srb_result_t srb_object_destroy( srb_context_t* ctx, srb_handle_t id );

/* FX control */
srb_result_t srb_fx_trigger( srb_context_t* ctx, srb_handle_t fx_id, uint32_t time_ms );
srb_result_t srb_fx_volume_set_live_spec(
	srb_context_t*                   ctx,
	srb_handle_t                     vol_id,
	const srb_fx_volume_live_spec_t* spec_or_null );

/* Engine CVar control */
srb_result_t srb_cvar_set( srb_context_t* ctx, const char* name, const char* value );
srb_result_t srb_cvar_get( srb_context_t* ctx, const char* name, char* out_buf, uint32_t out_cap );

/* Live asset reload & in-memory overrides */
srb_result_t srb_reload_decl_file( srb_context_t* ctx, const char* vfs_path, int force );
srb_result_t srb_reload_all_decls( srb_context_t* ctx, int force );
srb_result_t srb_override_decl_text(
	srb_context_t*  ctx,
	srb_decl_type_t type,
	const char*     decl_name,
	const char*     text_utf8, /* NULL reverts to disk */
	uint32_t        len );

srb_result_t srb_reload_image( srb_context_t* ctx, const char* image_name, int force );
srb_result_t srb_reload_all_images( srb_context_t* ctx, int force );
srb_result_t srb_override_image_rgba8(
	srb_context_t* ctx,
	const char*    image_name,
	uint32_t       width,
	uint32_t       height,
	const uint8_t* rgba8 ); /* NULL reverts to disk */

/* Frame execution */
srb_result_t srb_render_frame(
	srb_context_t*      ctx,
	const srb_camera_t* cam,
	uint32_t            flags,
	srb_frame_desc_t*   out_frame );

#ifdef __cplusplus
}
#endif

#endif /* SINK_RENDER_BRIDGE_H */
