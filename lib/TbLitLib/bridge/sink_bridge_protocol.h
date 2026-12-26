/*
===========================================================================
Sink Render Bridge (SRB) - Binary Wire & Shared-Memory Protocol
Pure C99 header shared verbatim between Sink engine and external clients.
===========================================================================
*/
#ifndef SINK_BRIDGE_PROTOCOL_H
#define SINK_BRIDGE_PROTOCOL_H

#include "sink_render_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SRB_WIRE_MAGIC   0x53524231u /* 'SRB1' */
#define SRB_WIRE_VERSION 1u

#define SRB_MAX_PAYLOAD_BYTES ( 256u * 1024u * 1024u )
#define SRB_SHM_NUM_SLOTS     2u

typedef enum srb_opcode_e {
	/* Requests (Client -> Host) */
	SRB_OP_HELLO          = 1,
	SRB_OP_RESIZE         = 2,
	SRB_OP_WORLD_CLEAR    = 3,
	SRB_OP_WORLDSPAWN_SET = 4,
	SRB_OP_MESH_UPSERT    = 5,
	SRB_OP_MESH_DESTROY   = 6,
	SRB_OP_OBJECT_UPSERT  = 7,
	SRB_OP_OBJECT_DESTROY = 8,
	SRB_OP_FX_TRIGGER     = 9,
	SRB_OP_FX_VOL_LIVE    = 10,
	SRB_OP_CVAR_SET       = 11,
	SRB_OP_CVAR_GET       = 12,
	SRB_OP_RELOAD_DECL    = 13,
	SRB_OP_OVERRIDE_DECL  = 14,
	SRB_OP_RELOAD_IMAGE   = 15,
	SRB_OP_OVERRIDE_IMAGE = 16,
	SRB_OP_RENDER_FRAME   = 17,
	SRB_OP_SHUTDOWN       = 18,

	/* Replies (Host -> Client) */
	SRB_OP_REPLY_OK       = 100,
	SRB_OP_REPLY_HELLO    = 101,
	SRB_OP_REPLY_FRAME    = 102,
	SRB_OP_REPLY_CVAR     = 103,
	SRB_OP_REPLY_ERROR    = 104
} srb_opcode_t;

typedef enum srb_caps_e {
	SRB_CAP_SHM_READBACK  = 1u << 0,
	SRB_CAP_DEPTH_R32F    = 1u << 1,
	SRB_CAP_REVERSED_Z    = 1u << 2,
	SRB_CAP_RT_SSR        = 1u << 3,
	SRB_CAP_FX_VOLUMES    = 1u << 4,
	SRB_CAP_MEDIA_VOLUMES = 1u << 5
} srb_caps_t;

#pragma pack(push, 1)

typedef struct srb_msg_header_s {
	uint32_t magic;
	uint32_t version;
	uint32_t opcode;
	uint32_t payload_bytes;
	uint64_t seq;
} srb_msg_header_t;

typedef struct srb_wire_hello_req_s {
	uint32_t api_version;
	uint32_t width;
	uint32_t height;
	uint32_t flags;
} srb_wire_hello_req_t;

typedef struct srb_wire_hello_ack_s {
	uint32_t api_version;
	uint32_t capabilities;
	uint32_t width;
	uint32_t height;
	uint32_t reversed_z;
	uint32_t top_down;
	char     gpu_name[128];
} srb_wire_hello_ack_t;

typedef struct srb_wire_resize_req_s {
	uint32_t width;
	uint32_t height;
} srb_wire_resize_req_t;

typedef struct srb_wire_mesh_upsert_hdr_s {
	uint64_t handle;
	float    origin[3];
	float    axis3x3[9];
	uint32_t flags;
	uint32_t num_surfs;
	/* Followed by num_surfs of srb_wire_surf_hdr_t + material bytes + verts + indices */
} srb_wire_mesh_upsert_hdr_t;

typedef struct srb_wire_surf_hdr_s {
	uint32_t material_len;
	uint32_t num_verts;
	uint32_t num_indices;
	uint32_t vertex_flags;
} srb_wire_surf_hdr_t;

typedef struct srb_wire_handle_req_s {
	uint64_t handle;
} srb_wire_handle_req_t;

typedef struct srb_wire_object_upsert_hdr_s {
	uint64_t handle;
	uint32_t kind;
	uint32_t has_local_bounds;
	float    local_bounds[6];
	uint32_t num_pairs;
	/* Followed by num_pairs of (uint32_t key_len, uint32_t val_len, key_bytes, val_bytes) */
} srb_wire_object_upsert_hdr_t;

typedef struct srb_wire_fx_trigger_req_s {
	uint64_t handle;
	uint32_t time_ms;
} srb_wire_fx_trigger_req_t;

typedef struct srb_wire_fx_vol_live_req_s {
	uint64_t                  handle;
	uint32_t                  has_spec;
	srb_fx_volume_live_spec_t spec;
} srb_wire_fx_vol_live_req_t;

typedef struct srb_wire_reload_req_s {
	uint32_t force;
	uint32_t all;      /* 1 = reload all; 0 = reload specific name/path */
	uint32_t name_len; /* bytes following */
} srb_wire_reload_req_t;

typedef struct srb_wire_override_decl_hdr_s {
	uint32_t decl_type;
	uint32_t revert;   /* 1 = revert to disk, 0 = override with text_len bytes */
	uint32_t name_len;
	uint32_t text_len;
	/* Followed by name_bytes + text_bytes */
} srb_wire_override_decl_hdr_t;

typedef struct srb_wire_override_image_hdr_s {
	uint32_t width;
	uint32_t height;
	uint32_t revert;   /* 1 = revert to disk */
	uint32_t name_len;
	/* Followed by name_bytes + (revert ? 0 : width*height*4) rgba8 bytes */
} srb_wire_override_image_hdr_t;

typedef struct srb_wire_render_req_s {
	srb_camera_t cam;
	uint32_t     flags;
} srb_wire_render_req_t;

typedef struct srb_wire_frame_reply_s {
	uint32_t width;
	uint32_t height;
	uint32_t color_pitch;
	uint32_t depth_pitch;
	uint32_t has_depth;
	uint32_t shm_generation;
	uint32_t slot_index;
	uint32_t reversed_z;
	uint32_t top_down;
	float    effective_z_near;
	float    jitter_px[2];
	uint64_t frame_seq;
	uint32_t gpu_time_us;
	uint32_t num_lights;
	uint32_t num_draws;
	uint64_t color_offset;
	uint64_t depth_offset;
	uint64_t shm_total_bytes;
	char     shm_name[128];
} srb_wire_frame_reply_t;

typedef struct srb_wire_error_reply_s {
	int32_t  code;
	uint32_t msg_len;
	/* Followed by msg_len UTF-8 bytes */
} srb_wire_error_reply_t;

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* SINK_BRIDGE_PROTOCOL_H */
