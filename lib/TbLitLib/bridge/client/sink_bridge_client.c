/*
===========================================================================
Sink Render Bridge (SRB) - Zero-Dependency Pure-C Client Library
Spawns/connects to out-of-process Sink (--render-bridge) over Named Pipe + SHM.
===========================================================================
*/
#include "../sink_render_bridge.h"
#include "../sink_bridge_protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define SRB_ERR_BUF_SIZE 1024
#define SRB_STDERR_BUF_SIZE 4096

#if defined(_MSC_VER)
#define SRB_TLS __declspec(thread)
#else
#define SRB_TLS _Thread_local
#endif

static SRB_TLS char s_srb_tls_error[SRB_ERR_BUF_SIZE];

static void srb_set_tls_error( const char* msg ) {
	if( !msg ) {
		s_srb_tls_error[0] = '\0';
		return;
	}
	strncpy( s_srb_tls_error, msg, SRB_ERR_BUF_SIZE - 1 );
	s_srb_tls_error[SRB_ERR_BUF_SIZE - 1] = '\0';
}

struct srb_context_s {
#if defined(_WIN32)
	HANDLE pipe;
	HANDLE io_event;
	HANDLE job;
	HANDLE proc;
	HANDLE stderr_read;
	HANDLE stderr_thread;
	HANDLE shm_handle;
	CRITICAL_SECTION stderr_cs;
	CRITICAL_SECTION io_cs;
#endif
	uint8_t* shm_base;
	uint64_t shm_size;
	uint32_t shm_generation;
	char     shm_name[128];

	uint64_t seq;
	int      connected;
	char     gpu_name[128];
	char     last_error[SRB_ERR_BUF_SIZE];
	char     stderr_tail[SRB_STDERR_BUF_SIZE];
	size_t   stderr_len;

	uint8_t* scratch_buf;
	size_t   scratch_cap;
};

static void srb_set_error( srb_context_t* ctx, const char* msg ) {
	srb_set_tls_error( msg );
	if( !ctx ) {
		return;
	}
	if( !msg ) {
		ctx->last_error[0] = '\0';
		return;
	}
	strncpy( ctx->last_error, msg, SRB_ERR_BUF_SIZE - 1 );
	ctx->last_error[SRB_ERR_BUF_SIZE - 1] = '\0';
}

static uint8_t* srb_ensure_scratch( srb_context_t* ctx, size_t needed ) {
	if( needed == 0 ) {
		return ctx->scratch_buf;
	}
	if( needed <= ctx->scratch_cap ) {
		return ctx->scratch_buf;
	}
	size_t next_cap = ctx->scratch_cap ? ctx->scratch_cap : 65536u;
	while( next_cap < needed ) {
		next_cap *= 2u;
	}
	uint8_t* p = ( uint8_t* )realloc( ctx->scratch_buf, next_cap );
	if( !p ) {
		return NULL;
	}
	ctx->scratch_buf = p;
	ctx->scratch_cap = next_cap;
	return p;
}

#if defined(_WIN32)

static DWORD WINAPI srb_stderr_reader_proc( LPVOID param ) {
	srb_context_t* ctx = ( srb_context_t* )param;
	char buf[512];
	DWORD nread = 0;
	while( ReadFile( ctx->stderr_read, buf, sizeof( buf ), &nread, NULL ) && nread > 0 ) {
		EnterCriticalSection( &ctx->stderr_cs );
		if( nread >= SRB_STDERR_BUF_SIZE - 1 ) {
			memcpy( ctx->stderr_tail, buf + ( nread - ( SRB_STDERR_BUF_SIZE - 1 ) ), SRB_STDERR_BUF_SIZE - 1 );
			ctx->stderr_len = SRB_STDERR_BUF_SIZE - 1;
		} else {
			if( ctx->stderr_len + nread >= SRB_STDERR_BUF_SIZE ) {
				size_t keep = ( SRB_STDERR_BUF_SIZE - 1 ) - nread;
				memmove( ctx->stderr_tail, ctx->stderr_tail + ( ctx->stderr_len - keep ), keep );
				ctx->stderr_len = keep;
			}
			memcpy( ctx->stderr_tail + ctx->stderr_len, buf, nread );
			ctx->stderr_len += nread;
		}
		ctx->stderr_tail[ctx->stderr_len] = '\0';
		LeaveCriticalSection( &ctx->stderr_cs );
	}
	return 0;
}

static void srb_append_stderr_to_error( srb_context_t* ctx, const char* prefix ) {
	char tmp[SRB_ERR_BUF_SIZE];
	EnterCriticalSection( &ctx->stderr_cs );
	if( ctx->stderr_len > 0 ) {
		const char* tail = ctx->stderr_tail;
		if( ctx->stderr_len > 512 ) {
			tail = ctx->stderr_tail + ( ctx->stderr_len - 512 );
		}
		snprintf( tmp, sizeof( tmp ), "%s | sink stderr: %s", prefix, tail );
	} else {
		snprintf( tmp, sizeof( tmp ), "%s", prefix );
	}
	LeaveCriticalSection( &ctx->stderr_cs );
	srb_set_error( ctx, tmp );
}

static int srb_wait_overlapped( srb_context_t* ctx, OVERLAPPED* ov, DWORD* out_bytes ) {
	const DWORD io_timeout_ms = 30000u;
	HANDLE waits[2];
	DWORD num_waits = 1;
	waits[0] = ctx->io_event;
	if( ctx->proc != NULL ) {
		waits[1] = ctx->proc;
		num_waits = 2;
	}
	DWORD wr = WaitForMultipleObjects( num_waits, waits, FALSE, io_timeout_ms );
	if( wr == WAIT_OBJECT_0 ) {
		return GetOverlappedResult( ctx->pipe, ov, out_bytes, FALSE ) ? 1 : 0;
	}
	/* CRITICAL WIN32 STACK SAFETY: cancel pending I/O AND drain kernel completion before popping stack OVERLAPPED */
	CancelIoEx( ctx->pipe, ov );
	DWORD dummy = 0;
	( void )GetOverlappedResult( ctx->pipe, ov, &dummy, TRUE );
	return 0;
}

static int srb_pipe_write_all( srb_context_t* ctx, const void* data, size_t len ) {
	const uint8_t* p = ( const uint8_t* )data;
	size_t remaining = len;
	while( remaining > 0 ) {
		DWORD chunk = ( remaining > 0x40000000u ) ? 0x40000000u : ( DWORD )remaining;
		DWORD written = 0;
		OVERLAPPED ov;
		memset( &ov, 0, sizeof( ov ) );
		ov.hEvent = ctx->io_event;
		ResetEvent( ctx->io_event );
		BOOL ok = WriteFile( ctx->pipe, p, chunk, &written, &ov );
		if( !ok ) {
			DWORD err = GetLastError();
			if( err != ERROR_IO_PENDING ) {
				return 0;
			}
			if( !srb_wait_overlapped( ctx, &ov, &written ) ) {
				return 0;
			}
		}
		if( written == 0 ) {
			return 0;
		}
		p += written;
		remaining -= written;
	}
	return 1;
}

static int srb_pipe_read_all( srb_context_t* ctx, void* data, size_t len ) {
	uint8_t* p = ( uint8_t* )data;
	size_t remaining = len;
	while( remaining > 0 ) {
		DWORD chunk = ( remaining > 0x40000000u ) ? 0x40000000u : ( DWORD )remaining;
		DWORD nread = 0;
		OVERLAPPED ov;
		memset( &ov, 0, sizeof( ov ) );
		ov.hEvent = ctx->io_event;
		ResetEvent( ctx->io_event );
		BOOL ok = ReadFile( ctx->pipe, p, chunk, &nread, &ov );
		if( !ok ) {
			DWORD err = GetLastError();
			if( err != ERROR_IO_PENDING ) {
				return 0;
			}
			if( !srb_wait_overlapped( ctx, &ov, &nread ) ) {
				return 0;
			}
		}
		if( nread == 0 ) {
			return 0;
		}
		p += nread;
		remaining -= nread;
	}
	return 1;
}

static srb_result_t srb_send_and_recv_locked(
	srb_context_t*    ctx,
	uint32_t          opcode,
	const void*       payload,
	uint32_t          payload_bytes,
	srb_msg_header_t* out_hdr,
	uint8_t**         out_payload )
{
	if( !ctx || !ctx->connected || ctx->pipe == INVALID_HANDLE_VALUE ) {
		return SRB_ERR_DISCONNECTED;
	}
	srb_msg_header_t hdr;
	hdr.magic         = SRB_WIRE_MAGIC;
	hdr.version       = SRB_WIRE_VERSION;
	hdr.opcode        = opcode;
	hdr.payload_bytes = payload_bytes;
	hdr.seq           = ++ctx->seq;

	if( !srb_pipe_write_all( ctx, &hdr, sizeof( hdr ) ) ||
		( payload_bytes > 0 && !srb_pipe_write_all( ctx, payload, payload_bytes ) ) ) {
		ctx->connected = 0;
		srb_append_stderr_to_error( ctx, "Pipe write failed (Sink bridge disconnected)" );
		return SRB_ERR_DISCONNECTED;
	}

	srb_msg_header_t rhdr;
	if( !srb_pipe_read_all( ctx, &rhdr, sizeof( rhdr ) ) ) {
		ctx->connected = 0;
		srb_append_stderr_to_error( ctx, "Pipe read failed (Sink bridge disconnected)" );
		return SRB_ERR_DISCONNECTED;
	}
	if( rhdr.magic != SRB_WIRE_MAGIC || rhdr.version != SRB_WIRE_VERSION || rhdr.payload_bytes > SRB_MAX_PAYLOAD_BYTES ) {
		ctx->connected = 0;
		srb_set_error( ctx, "Protocol framing or version mismatch from Sink bridge" );
		return SRB_ERR_VERSION_MISMATCH;
	}

	uint8_t* rbuf = NULL;
	if( rhdr.payload_bytes > 0 ) {
		rbuf = srb_ensure_scratch( ctx, rhdr.payload_bytes + 1u );
		if( !rbuf ) {
			ctx->connected = 0;
			srb_set_error( ctx, "Out of memory allocating Sink bridge reply buffer" );
			return SRB_ERR_OUT_OF_MEMORY;
		}
		if( !srb_pipe_read_all( ctx, rbuf, rhdr.payload_bytes ) ) {
			ctx->connected = 0;
			srb_append_stderr_to_error( ctx, "Pipe payload read failed (Sink bridge disconnected)" );
			return SRB_ERR_DISCONNECTED;
		}
		rbuf[rhdr.payload_bytes] = 0;
	}

	if( rhdr.opcode == SRB_OP_REPLY_ERROR ) {
		srb_result_t code = SRB_ERR_INTERNAL;
		if( rhdr.payload_bytes >= sizeof( srb_wire_error_reply_t ) ) {
			srb_wire_error_reply_t err;
			memcpy( &err, rbuf, sizeof( err ) );
			code = ( srb_result_t )err.code;
			if( err.msg_len > 0 && sizeof( err ) + err.msg_len <= rhdr.payload_bytes ) {
				char msg[SRB_ERR_BUF_SIZE];
				size_t copy_len = err.msg_len < ( SRB_ERR_BUF_SIZE - 1 ) ? err.msg_len : ( SRB_ERR_BUF_SIZE - 1 );
				memcpy( msg, rbuf + sizeof( err ), copy_len );
				msg[copy_len] = '\0';
				srb_set_error( ctx, msg );
			} else {
				srb_set_error( ctx, "Sink bridge returned error" );
			}
		} else {
			srb_set_error( ctx, "Sink bridge returned malformed error reply" );
		}
		return code;
	}

	if( out_hdr ) {
		*out_hdr = rhdr;
	}
	if( out_payload ) {
		*out_payload = rbuf;
	}
	return SRB_OK;
}

static srb_result_t srb_send_and_recv(
	srb_context_t*    ctx,
	uint32_t          opcode,
	const void*       payload,
	uint32_t          payload_bytes,
	srb_msg_header_t* out_hdr,
	uint8_t**         out_payload )
{
	if( !ctx ) {
		return SRB_ERR_DISCONNECTED;
	}
	EnterCriticalSection( &ctx->io_cs );
	srb_result_t res = srb_send_and_recv_locked( ctx, opcode, payload, payload_bytes, out_hdr, out_payload );
	LeaveCriticalSection( &ctx->io_cs );
	return res;
}

static void srb_unmap_shm( srb_context_t* ctx ) {
	if( ctx->shm_base ) {
		UnmapViewOfFile( ctx->shm_base );
		ctx->shm_base = NULL;
	}
	if( ctx->shm_handle ) {
		CloseHandle( ctx->shm_handle );
		ctx->shm_handle = NULL;
	}
	ctx->shm_size = 0;
	ctx->shm_generation = 0;
	ctx->shm_name[0] = '\0';
}

static srb_result_t srb_ensure_shm_mapped(
	srb_context_t* ctx,
	const char*    shm_name,
	uint32_t       generation,
	uint64_t       total_bytes )
{
	if( ctx->shm_base && ctx->shm_generation == generation &&
		strcmp( ctx->shm_name, shm_name ) == 0 && ctx->shm_size >= total_bytes ) {
		return SRB_OK;
	}
	srb_unmap_shm( ctx );

	wchar_t wname[256];
	int wlen = MultiByteToWideChar( CP_UTF8, 0, shm_name, -1, wname, 256 );
	if( wlen <= 0 ) {
		srb_set_error( ctx, "Invalid SHM name encoding" );
		return SRB_ERR_INTERNAL;
	}
	HANDLE h = OpenFileMappingW( FILE_MAP_READ, FALSE, wname );
	if( !h ) {
		srb_set_error( ctx, "OpenFileMappingW failed for Sink bridge frame buffer" );
		return SRB_ERR_INTERNAL;
	}
	void* base = MapViewOfFile( h, FILE_MAP_READ, 0, 0, ( SIZE_T )total_bytes );
	if( !base ) {
		CloseHandle( h );
		srb_set_error( ctx, "MapViewOfFile failed for Sink bridge frame buffer" );
		return SRB_ERR_OUT_OF_MEMORY;
	}
	ctx->shm_handle     = h;
	ctx->shm_base       = ( uint8_t* )base;
	ctx->shm_size       = total_bytes;
	ctx->shm_generation = generation;
	strncpy( ctx->shm_name, shm_name, sizeof( ctx->shm_name ) - 1 );
	ctx->shm_name[sizeof( ctx->shm_name ) - 1] = '\0';
	return SRB_OK;
}

static wchar_t* srb_utf8_to_wide( const char* s ) {
	if( !s ) {
		return NULL;
	}
	int n = MultiByteToWideChar( CP_UTF8, 0, s, -1, NULL, 0 );
	if( n <= 0 ) {
		return NULL;
	}
	wchar_t* w = ( wchar_t* )malloc( ( size_t )n * sizeof( wchar_t ) );
	if( !w ) {
		return NULL;
	}
	MultiByteToWideChar( CP_UTF8, 0, s, -1, w, n );
	return w;
}

#endif /* _WIN32 */

static FILE* srb_fopen_utf8( const char* path, const char* mode ) {
	if( !path || !mode ) {
		return NULL;
	}
#if defined(_WIN32)
	wchar_t* wpath = srb_utf8_to_wide( path );
	wchar_t* wmode = srb_utf8_to_wide( mode );
	FILE* fp = NULL;
	if( wpath && wmode ) {
		fp = _wfopen( wpath, wmode );
	}
	free( wpath );
	free( wmode );
	return fp;
#else
	return fopen( path, mode );
#endif
}

static int srb_file_exists_regular( const char* path ) {
	if( !path || path[0] == '\0' ) {
		return 0;
	}
#if defined(_WIN32)
	wchar_t* wpath = srb_utf8_to_wide( path );
	if( !wpath ) {
		return 0;
	}
	DWORD attr = GetFileAttributesW( wpath );
	free( wpath );
	return ( attr != INVALID_FILE_ATTRIBUTES && ( attr & FILE_ATTRIBUTE_DIRECTORY ) == 0 ) ? 1 : 0;
#else
	FILE* fp = fopen( path, "rb" );
	if( fp ) {
		fclose( fp );
		return 1;
	}
	return 0;
#endif
}

static const uint8_t* srb_find_bytes( const uint8_t* hay, size_t hay_len, const char* needle, size_t needle_len ) {
	if( !hay || !needle || needle_len == 0 || hay_len < needle_len ) {
		return NULL;
	}
	const uint8_t first = ( uint8_t )needle[0];
	size_t limit = hay_len - needle_len;
	for( size_t i = 0; i <= limit; ++i ) {
		if( hay[i] == first && memcmp( hay + i, needle, needle_len ) == 0 ) {
			return hay + i;
		}
	}
	return NULL;
}

srb_result_t srb_probe_executable( const char* exe_path, srb_probe_info_t* out_info ) {
	srb_set_tls_error( "" );
	if( out_info ) {
		memset( out_info, 0, sizeof( *out_info ) );
	}
	if( !exe_path || exe_path[0] == '\0' ) {
		srb_set_tls_error( "No engine executable path provided" );
		return SRB_ERR_INVALID_ARG;
	}
	if( !srb_file_exists_regular( exe_path ) ) {
		char msg[SRB_ERR_BUF_SIZE];
		snprintf( msg, sizeof( msg ), "Engine executable not found: %s", exe_path );
		srb_set_tls_error( msg );
		return SRB_ERR_NOT_FOUND;
	}

	FILE* fp = srb_fopen_utf8( exe_path, "rb" );
	if( !fp ) {
		char msg[SRB_ERR_BUF_SIZE];
		snprintf( msg, sizeof( msg ), "Could not open engine executable for reading: %s", exe_path );
		srb_set_tls_error( msg );
		return SRB_ERR_NOT_FOUND;
	}

	static const char kMarker[] = "SINK_RENDER_BRIDGE_CAPS_V1";
	const size_t kMarkerLen = sizeof( kMarker ) - 1u;
	enum { kChunkSize = 65536, kOverlap = 192 };
	uint8_t* buf = ( uint8_t* )malloc( kChunkSize + kOverlap );
	if( !buf ) {
		fclose( fp );
		srb_set_tls_error( "Out of memory while probing engine executable" );
		return SRB_ERR_OUT_OF_MEMORY;
	}

	size_t carry = 0;
	int found = 0;
	uint32_t api_ver = 0;
	uint32_t wire_ver = 0;

	for( ;; ) {
		size_t nread = fread( buf + carry, 1, kChunkSize, fp );
		size_t total = carry + nread;
		if( total == 0 ) {
			break;
		}
		const uint8_t* hit = srb_find_bytes( buf, total, kMarker, kMarkerLen );
		if( hit ) {
			size_t off = ( size_t )( hit - buf ) + kMarkerLen;
			/* Ensure metadata tail after marker is in buffer */
			char meta[160];
			memset( meta, 0, sizeof( meta ) );
			size_t avail = ( total > off ) ? ( total - off ) : 0;
			size_t copy_n = avail < ( sizeof( meta ) - 1u ) ? avail : ( sizeof( meta ) - 1u );
			if( copy_n > 0 ) {
				memcpy( meta, buf + off, copy_n );
			}
			if( copy_n < sizeof( meta ) - 1u ) {
				size_t extra = fread( meta + copy_n, 1, ( sizeof( meta ) - 1u ) - copy_n, fp );
				copy_n += extra;
			}
			/* Skip leading NUL separator between marker and kv string */
			size_t mpos = 0;
			while( mpos < copy_n && meta[mpos] == '\0' ) {
				++mpos;
			}
			const char* kv = meta + mpos;
			const char* p_api = strstr( kv, "api=" );
			const char* p_wire = strstr( kv, "wire=" );
			if( p_api ) {
				api_ver = ( uint32_t )strtoul( p_api + 4, NULL, 10 );
			}
			if( p_wire ) {
				wire_ver = ( uint32_t )strtoul( p_wire + 5, NULL, 10 );
			}
			found = 1;
			break;
		}
		if( nread == 0 ) {
			break;
		}
		carry = ( total > kOverlap ) ? kOverlap : total;
		memmove( buf, buf + ( total - carry ), carry );
	}

	free( buf );
	fclose( fp );

	if( !found ) {
		char msg[SRB_ERR_BUF_SIZE];
		snprintf( msg, sizeof( msg ),
			"Executable does not contain Sink Render Bridge hooks (missing SINK_RENDER_BRIDGE_CAPS_V1): %s",
			exe_path );
		srb_set_tls_error( msg );
		return SRB_ERR_UNSUPPORTED_ENGINE;
	}

	if( api_ver != SRB_API_VERSION ) {
		char msg[SRB_ERR_BUF_SIZE];
		snprintf( msg, sizeof( msg ),
			"Sink Render Bridge API mismatch in %s (engine api=%u, client api=%u)",
			exe_path, ( unsigned )api_ver, ( unsigned )SRB_API_VERSION );
		srb_set_tls_error( msg );
		return SRB_ERR_VERSION_MISMATCH;
	}

	if( out_info ) {
		out_info->api_version  = api_ver;
		out_info->wire_version = wire_ver;
		out_info->supported    = 1;
	}
	return SRB_OK;
}

static int srb_is_absolute_path( const char* p ) {
	if( !p || p[0] == '\0' ) {
		return 0;
	}
	if( p[0] == '/' || p[0] == '\\' ) {
		return 1;
	}
	if( ( ( p[0] >= 'A' && p[0] <= 'Z' ) || ( p[0] >= 'a' && p[0] <= 'z' ) ) && p[1] == ':' ) {
		return 1;
	}
	return 0;
}

static void srb_join_path( char* out, size_t cap, const char* dir, const char* rel ) {
	if( !out || cap == 0 ) {
		return;
	}
	if( !dir || dir[0] == '\0' || srb_is_absolute_path( rel ) ) {
		snprintf( out, cap, "%s", rel ? rel : "" );
		return;
	}
	size_t dlen = strlen( dir );
	while( dlen > 0 && ( dir[dlen - 1] == '/' || dir[dlen - 1] == '\\' ) ) {
		--dlen;
	}
	snprintf( out, cap, "%.*s/%s", ( int )dlen, dir, rel ? rel : "" );
}

static int srb_read_manifest_exe( const char* game_dir, char* out_exe, size_t out_cap ) {
	char manifest_path[1024];
	srb_join_path( manifest_path, sizeof( manifest_path ), game_dir, "sink_render_bridge.json" );
	FILE* fp = srb_fopen_utf8( manifest_path, "rb" );
	if( !fp ) {
		return 0;
	}
	char json[4096];
	size_t n = fread( json, 1, sizeof( json ) - 1u, fp );
	fclose( fp );
	json[n] = '\0';

	const char* key = strstr( json, "\"exe\"" );
	if( !key ) {
		return 0;
	}
	const char* colon = strchr( key + 5, ':' );
	if( !colon ) {
		return 0;
	}
	const char* q1 = strchr( colon + 1, '"' );
	if( !q1 ) {
		return 0;
	}
	++q1;
	char raw[1024];
	size_t w = 0;
	while( *q1 && *q1 != '"' && w + 1 < sizeof( raw ) ) {
		if( *q1 == '\\' && q1[1] != '\0' ) {
			++q1;
		}
		raw[w++] = *q1++;
	}
	raw[w] = '\0';
	if( w == 0 ) {
		return 0;
	}
	srb_join_path( out_exe, out_cap, game_dir, raw );
	return 1;
}

srb_result_t srb_discover_engine( const char* game_dir, srb_discovery_t* out_result ) {
	srb_set_tls_error( "" );
	if( out_result ) {
		memset( out_result, 0, sizeof( *out_result ) );
	}
	if( !game_dir || game_dir[0] == '\0' ) {
		srb_set_tls_error( "No game folder configured" );
		return SRB_ERR_INVALID_ARG;
	}

	char first_unhooked[1024];
	first_unhooked[0] = '\0';

	/* 1. Optional hook manifest: <game_dir>/sink_render_bridge.json */
	char manifest_exe[1024];
	if( srb_read_manifest_exe( game_dir, manifest_exe, sizeof( manifest_exe ) ) ) {
		if( srb_file_exists_regular( manifest_exe ) ) {
			srb_probe_info_t info;
			srb_result_t pr = srb_probe_executable( manifest_exe, &info );
			if( pr == SRB_OK ) {
				if( out_result ) {
					snprintf( out_result->exe_path, sizeof( out_result->exe_path ), "%s", manifest_exe );
					out_result->probe = info;
				}
				return SRB_OK;
			}
			snprintf( first_unhooked, sizeof( first_unhooked ), "%s", manifest_exe );
		}
	}

	/* 2. Standard Sink / RBDoom3BFG executables directly inside <game_dir> or <game_dir>/bin */
#if defined(_WIN32)
	static const char* kCandidates[] = {
		"Sink.exe",
		"RBDoom3BFG.exe",
		"bin/Sink.exe",
		"bin/RBDoom3BFG.exe"
	};
#else
	static const char* kCandidates[] = {
		"Sink",
		"sink",
		"RBDoom3BFG",
		"rbdoom3bfg",
		"bin/Sink",
		"bin/RBDoom3BFG"
	};
#endif
	const size_t num_candidates = sizeof( kCandidates ) / sizeof( kCandidates[0] );
	for( size_t i = 0; i < num_candidates; ++i ) {
		char cand[1024];
		srb_join_path( cand, sizeof( cand ), game_dir, kCandidates[i] );
		if( !srb_file_exists_regular( cand ) ) {
			continue;
		}
		srb_probe_info_t info;
		srb_result_t pr = srb_probe_executable( cand, &info );
		if( pr == SRB_OK ) {
			if( out_result ) {
				snprintf( out_result->exe_path, sizeof( out_result->exe_path ), "%s", cand );
				out_result->probe = info;
			}
			return SRB_OK;
		}
		if( first_unhooked[0] == '\0' ) {
			snprintf( first_unhooked, sizeof( first_unhooked ), "%s", cand );
		}
	}

	if( first_unhooked[0] != '\0' ) {
		if( out_result ) {
			snprintf( out_result->exe_path, sizeof( out_result->exe_path ), "%s", first_unhooked );
		}
		char msg[SRB_ERR_BUF_SIZE];
		snprintf( msg, sizeof( msg ),
			"Found %s, but it does not have Sink Render Bridge hooks.",
			first_unhooked );
		srb_set_tls_error( msg );
		return SRB_ERR_UNSUPPORTED_ENGINE;
	}

	char msg[SRB_ERR_BUF_SIZE];
	snprintf( msg, sizeof( msg ), "No Sink or RBDoom3BFG executable found in %s", game_dir );
	srb_set_tls_error( msg );
	return SRB_ERR_NOT_FOUND;
}

srb_result_t srb_create( const srb_init_desc_t* desc, srb_context_t** out_ctx ) {
	srb_set_tls_error( "" );
	if( !desc || !out_ctx ) {
		srb_set_tls_error( "Invalid arguments to srb_create" );
		return SRB_ERR_INVALID_ARG;
	}
	*out_ctx = NULL;
	if( desc->api_version != SRB_API_VERSION ) {
		srb_set_tls_error( "Sink Render Bridge API version mismatch" );
		return SRB_ERR_VERSION_MISMATCH;
	}
	if( !desc->engine_exe_path || desc->engine_exe_path[0] == '\0' ) {
		srb_set_tls_error( "No Sink engine executable path provided" );
		return SRB_ERR_INVALID_ARG;
	}

	/* Verify engine executable actually carries Sink Render Bridge hooks before spawning */
	{
		srb_probe_info_t probe_info;
		srb_result_t pr = srb_probe_executable( desc->engine_exe_path, &probe_info );
		if( pr != SRB_OK ) {
			return pr;
		}
	}

#if !defined(_WIN32)
	return SRB_ERR_INTERNAL;
#else
	srb_context_t* ctx = ( srb_context_t* )calloc( 1, sizeof( srb_context_t ) );
	if( !ctx ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	ctx->pipe = INVALID_HANDLE_VALUE;
	ctx->io_event = CreateEventW( NULL, TRUE, FALSE, NULL );
	InitializeCriticalSection( &ctx->stderr_cs );
	InitializeCriticalSection( &ctx->io_cs );

	static volatile LONG s_nonce = 0;
	LONG nonce = InterlockedIncrement( &s_nonce );
	DWORD pid = GetCurrentProcessId();
	ULONGLONG tick = GetTickCount64();

	char pipe_name[128];
	snprintf( pipe_name, sizeof( pipe_name ), "\\\\.\\pipe\\sink_bridge_%lu_%ld_%llu",
		( unsigned long )pid, ( long )nonce, ( unsigned long long )tick );

	wchar_t* wpipe = srb_utf8_to_wide( pipe_name );
	if( !wpipe ) {
		srb_destroy( ctx );
		return SRB_ERR_OUT_OF_MEMORY;
	}

	/* Create pipe with FILE_FLAG_OVERLAPPED only for timed ConnectNamedPipe, or use blocking after connect?
	   In Win32, overlapped handle requires OVERLAPPED on every ReadFile/WriteFile, so instead create synchronous
	   pipe or wait via helper? Better: create overlapped ONLY? No, WaitNamedPipe works client->server; here
	   client creates the named pipe server so it exists BEFORE Spawn, avoiding race conditions.
	   Wait: if we create with FILE_FLAG_OVERLAPPED, we must pass OVERLAPPED to Read/Write, OR we can spawn
	   a 1-shot connect thread? Actually passing OVERLAPPED to ConnectNamedPipe requires FILE_FLAG_OVERLAPPED.
	   Let's keep it ultra-clean: create a synchronous pipe and have a tiny wait? No—if child crashes before
	   connecting, synchronous ConnectNamedPipe hangs forever!
	   So use a tiny connect thread OR let child create nothing? Wait: OVERLAPPED helper for Read/Write is only
	   15 lines and is 100% cancelable! Even simpler: create pipe with FILE_FLAG_OVERLAPPED and pass a stack
	   OVERLAPPED + GetOverlappedResult in read_all/write_all! Wait—let's check: does ReadFile with stack
	   OVERLAPPED + manual-reset event work synchronously AND allow timed ConnectNamedPipe? YES! */
	HANDLE hPipe = CreateNamedPipeW(
		wpipe,
		PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
		PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
		1,
		1024 * 1024,
		1024 * 1024,
		0,
		NULL );
	free( wpipe );
	if( hPipe == INVALID_HANDLE_VALUE ) {
		srb_set_error( ctx, "CreateNamedPipeW failed" );
		srb_destroy( ctx );
		return SRB_ERR_SPAWN_FAILED;
	}
	ctx->pipe = hPipe;

	/* Job object ensures child Sink process is killed if parent exits or crashes */
	HANDLE hJob = CreateJobObjectW( NULL, NULL );
	if( hJob ) {
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
		memset( &jeli, 0, sizeof( jeli ) );
		jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject( hJob, JobObjectExtendedLimitInformation, &jeli, sizeof( jeli ) );
		ctx->job = hJob;
	}

	/* Anonymous pipe for child stderr capture */
	SECURITY_ATTRIBUTES sa;
	memset( &sa, 0, sizeof( sa ) );
	sa.nLength = sizeof( sa );
	sa.bInheritHandle = TRUE;
	HANDLE stderr_r = NULL, stderr_w = NULL;
	if( CreatePipe( &stderr_r, &stderr_w, &sa, 0 ) ) {
		SetHandleInformation( stderr_r, HANDLE_FLAG_INHERIT, 0 );
		ctx->stderr_read = stderr_r;
		ctx->stderr_thread = CreateThread( NULL, 0, srb_stderr_reader_proc, ctx, 0, NULL );
	}

	/* Build command line */
	uint32_t init_w = desc->width < 16u ? 16u : desc->width;
	uint32_t init_h = desc->height < 16u ? 16u : desc->height;
	char cmdline[4096];
	int pos = snprintf( cmdline, sizeof( cmdline ),
		"\"%s\" --render-bridge \"%s\" +set r_graphicsAPI vulkan +set r_useValidationLayers 0 +set r_windowWidth %u +set r_windowHeight %u",
		desc->engine_exe_path, pipe_name, ( unsigned )init_w, ( unsigned )init_h );
	if( desc->basepath && desc->basepath[0] != '\0' && pos > 0 && ( size_t )pos < sizeof( cmdline ) ) {
		pos += snprintf( cmdline + pos, sizeof( cmdline ) - ( size_t )pos, " +set fs_basepath \"%s\"", desc->basepath );
	}
	if( desc->fs_game && desc->fs_game[0] != '\0' && pos > 0 && ( size_t )pos < sizeof( cmdline ) ) {
		pos += snprintf( cmdline + pos, sizeof( cmdline ) - ( size_t )pos, " +set fs_game \"%s\"", desc->fs_game );
	}
	if( desc->extra_args && desc->extra_args[0] != '\0' && pos > 0 && ( size_t )pos < sizeof( cmdline ) ) {
		pos += snprintf( cmdline + pos, sizeof( cmdline ) - ( size_t )pos, " %s", desc->extra_args );
	}

	wchar_t* wcmd = srb_utf8_to_wide( cmdline );
	wchar_t* wcwd = ( desc->basepath && desc->basepath[0] != '\0' ) ? srb_utf8_to_wide( desc->basepath ) : NULL;
	if( !wcmd ) {
		if( stderr_w ) CloseHandle( stderr_w );
		free( wcwd );
		srb_destroy( ctx );
		return SRB_ERR_OUT_OF_MEMORY;
	}

	/* Begin overlapped ConnectNamedPipe BEFORE spawning child so there is zero race */
	OVERLAPPED ov;
	memset( &ov, 0, sizeof( ov ) );
	ov.hEvent = CreateEventW( NULL, TRUE, FALSE, NULL );
	BOOL conn_ok = ConnectNamedPipe( ctx->pipe, &ov );
	DWORD conn_err = conn_ok ? ERROR_SUCCESS : GetLastError();
	if( !conn_ok && conn_err != ERROR_IO_PENDING && conn_err != ERROR_PIPE_CONNECTED ) {
		CloseHandle( ov.hEvent );
		if( stderr_w ) CloseHandle( stderr_w );
		free( wcmd );
		free( wcwd );
		srb_set_error( ctx, "ConnectNamedPipe failed" );
		srb_destroy( ctx );
		return SRB_ERR_SPAWN_FAILED;
	}
	if( conn_err == ERROR_PIPE_CONNECTED ) {
		SetEvent( ov.hEvent );
	}

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	memset( &si, 0, sizeof( si ) );
	memset( &pi, 0, sizeof( pi ) );
	si.cb = sizeof( si );
	if( stderr_w ) {
		si.dwFlags |= STARTF_USESTDHANDLES;
		si.hStdOutput = stderr_w;
		si.hStdError  = stderr_w;
		si.hStdInput  = GetStdHandle( STD_INPUT_HANDLE );
	}

	BOOL spawned = CreateProcessW(
		NULL,
		wcmd,
		NULL,
		NULL,
		stderr_w ? TRUE : FALSE,
		CREATE_NO_WINDOW | CREATE_SUSPENDED,
		NULL,
		wcwd,
		&si,
		&pi );
	free( wcmd );
	free( wcwd );
	if( stderr_w ) {
		CloseHandle( stderr_w );
	}

	if( !spawned ) {
		DWORD gle = GetLastError();
		CancelIoEx( ctx->pipe, &ov );
		DWORD dummy = 0;
		( void )GetOverlappedResult( ctx->pipe, &ov, &dummy, TRUE );
		CloseHandle( ov.hEvent );
		char msg[SRB_ERR_BUF_SIZE];
		snprintf( msg, sizeof( msg ), "CreateProcessW failed to launch Sink engine (Win32 error %lu)", ( unsigned long )gle );
		srb_set_error( ctx, msg );
		srb_destroy( ctx );
		return SRB_ERR_SPAWN_FAILED;
	}

	if( ctx->job ) {
		AssignProcessToJobObject( ctx->job, pi.hProcess );
	}
	ResumeThread( pi.hThread );
	CloseHandle( pi.hThread );
	ctx->proc = pi.hProcess;

	/* Wait for either pipe connect OR premature child exit OR timeout */
	DWORD timeout = desc->timeout_ms ? desc->timeout_ms : 30000u;
	HANDLE waits[2] = { ov.hEvent, ctx->proc };
	DWORD wr = WaitForMultipleObjects( 2, waits, FALSE, timeout );
	if( wr == WAIT_OBJECT_0 ) {
		DWORD dummy = 0;
		if( !GetOverlappedResult( ctx->pipe, &ov, &dummy, FALSE ) ) {
			CloseHandle( ov.hEvent );
			srb_append_stderr_to_error( ctx, "Overlapped pipe connect failed" );
			srb_destroy( ctx );
			return SRB_ERR_SPAWN_FAILED;
		}
	} else if( wr == WAIT_OBJECT_0 + 1 ) {
		DWORD exit_code = 0;
		GetExitCodeProcess( ctx->proc, &exit_code );
		CancelIoEx( ctx->pipe, &ov );
		DWORD dummy = 0;
		( void )GetOverlappedResult( ctx->pipe, &ov, &dummy, TRUE );
		CloseHandle( ov.hEvent );
		Sleep( 50 ); /* allow stderr thread to drain final bytes */
		char prefix[128];
		snprintf( prefix, sizeof( prefix ), "Sink bridge exited before connecting (exit code %lu)", ( unsigned long )exit_code );
		srb_append_stderr_to_error( ctx, prefix );
		srb_destroy( ctx );
		return SRB_ERR_SPAWN_FAILED;
	} else {
		CancelIoEx( ctx->pipe, &ov );
		DWORD dummy = 0;
		( void )GetOverlappedResult( ctx->pipe, &ov, &dummy, TRUE );
		CloseHandle( ov.hEvent );
		srb_append_stderr_to_error( ctx, "Timed out waiting for Sink bridge to connect" );
		srb_destroy( ctx );
		return SRB_ERR_TIMEOUT;
	}
	CloseHandle( ov.hEvent );

	/* Note: because hPipe was opened with FILE_FLAG_OVERLAPPED, we must perform overlapped I/O on it!
	   Wait: let's replace srb_pipe_read_all / srb_pipe_write_all with overlapped-safe helpers right below! */
	ctx->connected = 1;

	/* Send HELLO handshake */
	srb_wire_hello_req_t hreq;
	hreq.api_version = SRB_API_VERSION;
	hreq.width       = init_w;
	hreq.height      = init_h;
	hreq.flags       = 0;

	srb_msg_header_t rhdr;
	uint8_t* rbuf = NULL;
	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_HELLO, &hreq, sizeof( hreq ), &rhdr, &rbuf );
	if( res != SRB_OK || rhdr.opcode != SRB_OP_REPLY_HELLO || rhdr.payload_bytes < sizeof( srb_wire_hello_ack_t ) ) {
		srb_destroy( ctx );
		return ( res != SRB_OK ) ? res : SRB_ERR_VERSION_MISMATCH;
	}
	srb_wire_hello_ack_t ack;
	memcpy( &ack, rbuf, sizeof( ack ) );
	if( ack.api_version != SRB_API_VERSION ) {
		srb_destroy( ctx );
		return SRB_ERR_VERSION_MISMATCH;
	}
	strncpy( ctx->gpu_name, ack.gpu_name, sizeof( ctx->gpu_name ) - 1 );
	ctx->gpu_name[sizeof( ctx->gpu_name ) - 1] = '\0';

	*out_ctx = ctx;
	return SRB_OK;
#endif
}

void srb_destroy( srb_context_t* ctx ) {
	if( !ctx ) {
		return;
	}
#if defined(_WIN32)
	if( ctx->connected && ctx->pipe != INVALID_HANDLE_VALUE ) {
		srb_msg_header_t rhdr;
		( void )srb_send_and_recv( ctx, SRB_OP_SHUTDOWN, NULL, 0, &rhdr, NULL );
		ctx->connected = 0;
	}
	srb_unmap_shm( ctx );
	if( ctx->pipe != INVALID_HANDLE_VALUE ) {
		DisconnectNamedPipe( ctx->pipe );
		CloseHandle( ctx->pipe );
		ctx->pipe = INVALID_HANDLE_VALUE;
	}
	if( ctx->io_event ) {
		CloseHandle( ctx->io_event );
		ctx->io_event = NULL;
	}
	/* Stop child process and job FIRST so the child closes its stderr_w pipe end and
	   srb_stderr_reader_proc exits cleanly with ERROR_BROKEN_PIPE before we free ctx. */
	if( ctx->proc ) {
		if( WaitForSingleObject( ctx->proc, 2000 ) == WAIT_TIMEOUT ) {
			TerminateProcess( ctx->proc, 0 );
			WaitForSingleObject( ctx->proc, 1000 );
		}
		CloseHandle( ctx->proc );
		ctx->proc = NULL;
	}
	if( ctx->job ) {
		CloseHandle( ctx->job );
		ctx->job = NULL;
	}
	if( ctx->stderr_thread ) {
		if( WaitForSingleObject( ctx->stderr_thread, 2000 ) == WAIT_TIMEOUT ) {
			CancelSynchronousIo( ctx->stderr_thread );
			WaitForSingleObject( ctx->stderr_thread, 1000 );
		}
		CloseHandle( ctx->stderr_thread );
		ctx->stderr_thread = NULL;
	}
	if( ctx->stderr_read ) {
		CloseHandle( ctx->stderr_read );
		ctx->stderr_read = NULL;
	}
	DeleteCriticalSection( &ctx->stderr_cs );
	DeleteCriticalSection( &ctx->io_cs );
#endif
	free( ctx->scratch_buf );
	free( ctx );
}

int srb_is_connected( const srb_context_t* ctx ) {
	return ctx ? ctx->connected : 0;
}

const char* srb_get_last_error( const srb_context_t* ctx ) {
	return ctx ? ctx->last_error : s_srb_tls_error;
}

const char* srb_get_gpu_name( const srb_context_t* ctx ) {
	return ctx ? ctx->gpu_name : "";
}

srb_result_t srb_resize( srb_context_t* ctx, uint32_t width, uint32_t height ) {
#if !defined(_WIN32)
	( void )ctx; ( void )width; ( void )height;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || width < 16u || height < 16u ) {
		return SRB_ERR_INVALID_ARG;
	}
	srb_wire_resize_req_t req;
	req.width  = width > 8192u ? 8192u : width;
	req.height = height > 8192u ? 8192u : height;
	return srb_send_and_recv( ctx, SRB_OP_RESIZE, &req, sizeof( req ), NULL, NULL );
#endif
}

srb_result_t srb_world_clear( srb_context_t* ctx, const char* scene_name ) {
#if !defined(_WIN32)
	( void )ctx; ( void )scene_name;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx ) {
		return SRB_ERR_INVALID_ARG;
	}
	const char* name = scene_name ? scene_name : "";
	uint32_t len = ( uint32_t )strlen( name );
	return srb_send_and_recv( ctx, SRB_OP_WORLD_CLEAR, name, len, NULL, NULL );
#endif
}

static size_t srb_calc_dict_bytes( const srb_dict_t* dict ) {
	size_t total = sizeof( uint32_t );
	if( !dict || !dict->pairs ) {
		return total;
	}
	for( uint32_t i = 0; i < dict->count; ++i ) {
		const char* k = dict->pairs[i].key ? dict->pairs[i].key : "";
		const char* v = dict->pairs[i].value ? dict->pairs[i].value : "";
		total += 2u * sizeof( uint32_t ) + strlen( k ) + strlen( v );
	}
	return total;
}

static uint8_t* srb_write_dict_pairs( uint8_t* dst, const srb_dict_t* dict ) {
	uint32_t count = ( dict && dict->pairs ) ? dict->count : 0u;
	for( uint32_t i = 0; i < count; ++i ) {
		const char* k = dict->pairs[i].key ? dict->pairs[i].key : "";
		const char* v = dict->pairs[i].value ? dict->pairs[i].value : "";
		uint32_t klen = ( uint32_t )strlen( k );
		uint32_t vlen = ( uint32_t )strlen( v );
		memcpy( dst, &klen, sizeof( klen ) ); dst += sizeof( klen );
		memcpy( dst, &vlen, sizeof( vlen ) ); dst += sizeof( vlen );
		if( klen ) { memcpy( dst, k, klen ); dst += klen; }
		if( vlen ) { memcpy( dst, v, vlen ); dst += vlen; }
	}
	return dst;
}

srb_result_t srb_worldspawn_set( srb_context_t* ctx, const srb_dict_t* args ) {
#if !defined(_WIN32)
	( void )ctx; ( void )args;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx ) {
		return SRB_ERR_INVALID_ARG;
	}
	size_t total = srb_calc_dict_bytes( args );
	if( total > SRB_MAX_PAYLOAD_BYTES ) {
		return SRB_ERR_INVALID_ARG;
	}
	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	uint32_t count = ( args && args->pairs ) ? args->count : 0u;
	memcpy( buf, &count, sizeof( count ) );
	srb_write_dict_pairs( buf + sizeof( count ), args );
	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_WORLDSPAWN_SET, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_mesh_upsert(
	srb_context_t*            ctx,
	srb_handle_t              id,
	const srb_surface_desc_t* surfs,
	uint32_t                  num_surfs,
	const float               origin[3],
	const float               axis3x3[9],
	uint32_t                  flags )
{
#if !defined(_WIN32)
	( void )ctx; ( void )id; ( void )surfs; ( void )num_surfs; ( void )origin; ( void )axis3x3; ( void )flags;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || id == 0 ) {
		return SRB_ERR_INVALID_ARG;
	}
	if( num_surfs > 0 && !surfs ) {
		return SRB_ERR_INVALID_ARG;
	}

	size_t total = sizeof( srb_wire_mesh_upsert_hdr_t );
	for( uint32_t i = 0; i < num_surfs; ++i ) {
		const char* mat = surfs[i].material_name ? surfs[i].material_name : "";
		total += sizeof( srb_wire_surf_hdr_t );
		total += strlen( mat );
		total += ( size_t )surfs[i].num_verts * sizeof( srb_vertex_t );
		total += ( size_t )surfs[i].num_indices * sizeof( uint32_t );
	}
	if( total > SRB_MAX_PAYLOAD_BYTES ) {
		return SRB_ERR_INVALID_ARG;
	}

	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	srb_wire_mesh_upsert_hdr_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );
	hdr.handle    = id;
	hdr.flags     = flags;
	hdr.num_surfs = num_surfs;
	if( origin ) {
		memcpy( hdr.origin, origin, sizeof( hdr.origin ) );
	}
	if( axis3x3 ) {
		memcpy( hdr.axis3x3, axis3x3, sizeof( hdr.axis3x3 ) );
	} else {
		hdr.axis3x3[0] = 1.0f;
		hdr.axis3x3[4] = 1.0f;
		hdr.axis3x3[8] = 1.0f;
	}
	uint8_t* p = buf;
	memcpy( p, &hdr, sizeof( hdr ) );
	p += sizeof( hdr );

	for( uint32_t i = 0; i < num_surfs; ++i ) {
		const char* mat = surfs[i].material_name ? surfs[i].material_name : "";
		srb_wire_surf_hdr_t sh;
		sh.material_len = ( uint32_t )strlen( mat );
		sh.num_verts    = surfs[i].num_verts;
		sh.num_indices  = surfs[i].num_indices;
		sh.vertex_flags = surfs[i].vertex_flags;
		memcpy( p, &sh, sizeof( sh ) ); p += sizeof( sh );
		if( sh.material_len ) {
			memcpy( p, mat, sh.material_len ); p += sh.material_len;
		}
		if( sh.num_verts ) {
			size_t vb = ( size_t )sh.num_verts * sizeof( srb_vertex_t );
			memcpy( p, surfs[i].verts, vb ); p += vb;
		}
		if( sh.num_indices ) {
			size_t ib = ( size_t )sh.num_indices * sizeof( uint32_t );
			memcpy( p, surfs[i].indices, ib ); p += ib;
		}
	}

	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_MESH_UPSERT, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_mesh_destroy( srb_context_t* ctx, srb_handle_t id ) {
#if !defined(_WIN32)
	( void )ctx; ( void )id;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || id == 0 ) {
		return SRB_ERR_INVALID_ARG;
	}
	srb_wire_handle_req_t req;
	req.handle = id;
	return srb_send_and_recv( ctx, SRB_OP_MESH_DESTROY, &req, sizeof( req ), NULL, NULL );
#endif
}

srb_result_t srb_object_upsert(
	srb_context_t*    ctx,
	srb_handle_t      id,
	srb_object_kind_t kind,
	const srb_dict_t* spawnargs,
	const float*      opt_local_bounds6 )
{
#if !defined(_WIN32)
	( void )ctx; ( void )id; ( void )kind; ( void )spawnargs; ( void )opt_local_bounds6;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || id == 0 ) {
		return SRB_ERR_INVALID_ARG;
	}
	size_t dict_bytes = srb_calc_dict_bytes( spawnargs ) - sizeof( uint32_t );
	size_t total = sizeof( srb_wire_object_upsert_hdr_t ) + dict_bytes;
	if( total > SRB_MAX_PAYLOAD_BYTES ) {
		return SRB_ERR_INVALID_ARG;
	}
	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	srb_wire_object_upsert_hdr_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );
	hdr.handle           = id;
	hdr.kind             = ( uint32_t )kind;
	hdr.has_local_bounds = opt_local_bounds6 ? 1u : 0u;
	if( opt_local_bounds6 ) {
		memcpy( hdr.local_bounds, opt_local_bounds6, sizeof( hdr.local_bounds ) );
	}
	hdr.num_pairs = ( spawnargs && spawnargs->pairs ) ? spawnargs->count : 0u;
	memcpy( buf, &hdr, sizeof( hdr ) );
	srb_write_dict_pairs( buf + sizeof( hdr ), spawnargs );

	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_OBJECT_UPSERT, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_object_destroy( srb_context_t* ctx, srb_handle_t id ) {
#if !defined(_WIN32)
	( void )ctx; ( void )id;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || id == 0 ) {
		return SRB_ERR_INVALID_ARG;
	}
	srb_wire_handle_req_t req;
	req.handle = id;
	return srb_send_and_recv( ctx, SRB_OP_OBJECT_DESTROY, &req, sizeof( req ), NULL, NULL );
#endif
}

srb_result_t srb_fx_trigger( srb_context_t* ctx, srb_handle_t fx_id, uint32_t time_ms ) {
#if !defined(_WIN32)
	( void )ctx; ( void )fx_id; ( void )time_ms;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx ) {
		return SRB_ERR_INVALID_ARG;
	}
	srb_wire_fx_trigger_req_t req;
	req.handle  = fx_id;
	req.time_ms = time_ms;
	return srb_send_and_recv( ctx, SRB_OP_FX_TRIGGER, &req, sizeof( req ), NULL, NULL );
#endif
}

srb_result_t srb_fx_volume_set_live_spec(
	srb_context_t*                   ctx,
	srb_handle_t                     vol_id,
	const srb_fx_volume_live_spec_t* spec_or_null )
{
#if !defined(_WIN32)
	( void )ctx; ( void )vol_id; ( void )spec_or_null;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || vol_id == 0 ) {
		return SRB_ERR_INVALID_ARG;
	}
	srb_wire_fx_vol_live_req_t req;
	memset( &req, 0, sizeof( req ) );
	req.handle   = vol_id;
	req.has_spec = spec_or_null ? 1u : 0u;
	if( spec_or_null ) {
		req.spec = *spec_or_null;
	}
	return srb_send_and_recv( ctx, SRB_OP_FX_VOL_LIVE, &req, sizeof( req ), NULL, NULL );
#endif
}

srb_result_t srb_cvar_set( srb_context_t* ctx, const char* name, const char* value ) {
#if !defined(_WIN32)
	( void )ctx; ( void )name; ( void )value;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || !name ) {
		return SRB_ERR_INVALID_ARG;
	}
	const char* val = value ? value : "";
	uint32_t nlen = ( uint32_t )strlen( name );
	uint32_t vlen = ( uint32_t )strlen( val );
	size_t total = 2u * sizeof( uint32_t ) + nlen + vlen;
	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	uint8_t* p = buf;
	memcpy( p, &nlen, sizeof( nlen ) ); p += sizeof( nlen );
	memcpy( p, &vlen, sizeof( vlen ) ); p += sizeof( vlen );
	if( nlen ) { memcpy( p, name, nlen ); p += nlen; }
	if( vlen ) { memcpy( p, val, vlen ); p += vlen; }
	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_CVAR_SET, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_cvar_get( srb_context_t* ctx, const char* name, char* out_buf, uint32_t out_cap ) {
#if !defined(_WIN32)
	( void )ctx; ( void )name; ( void )out_buf; ( void )out_cap;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || !name || !out_buf || out_cap == 0 ) {
		return SRB_ERR_INVALID_ARG;
	}
	srb_msg_header_t rhdr;
	uint8_t* rbuf = NULL;
	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_CVAR_GET, name, ( uint32_t )strlen( name ), &rhdr, &rbuf );
	if( res != SRB_OK ) {
		return res;
	}
	uint32_t copy_len = rhdr.payload_bytes < ( out_cap - 1u ) ? rhdr.payload_bytes : ( out_cap - 1u );
	if( copy_len && rbuf ) {
		memcpy( out_buf, rbuf, copy_len );
	}
	out_buf[copy_len] = '\0';
	return SRB_OK;
#endif
}

static srb_result_t srb_send_reload( srb_context_t* ctx, uint32_t opcode, const char* name, int force, int all ) {
#if !defined(_WIN32)
	( void )ctx; ( void )opcode; ( void )name; ( void )force; ( void )all;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx ) {
		return SRB_ERR_INVALID_ARG;
	}
	const char* n = name ? name : "";
	uint32_t nlen = ( uint32_t )strlen( n );
	size_t total = sizeof( srb_wire_reload_req_t ) + nlen;
	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	srb_wire_reload_req_t hdr;
	hdr.force    = force ? 1u : 0u;
	hdr.all      = all ? 1u : 0u;
	hdr.name_len = nlen;
	memcpy( buf, &hdr, sizeof( hdr ) );
	if( nlen ) {
		memcpy( buf + sizeof( hdr ), n, nlen );
	}
	srb_result_t res = srb_send_and_recv( ctx, opcode, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_reload_decl_file( srb_context_t* ctx, const char* vfs_path, int force ) {
	if( !vfs_path || vfs_path[0] == '\0' ) {
		return SRB_ERR_INVALID_ARG;
	}
	return srb_send_reload( ctx, SRB_OP_RELOAD_DECL, vfs_path, force, 0 );
}

srb_result_t srb_reload_all_decls( srb_context_t* ctx, int force ) {
	return srb_send_reload( ctx, SRB_OP_RELOAD_DECL, "", force, 1 );
}

srb_result_t srb_override_decl_text(
	srb_context_t*  ctx,
	srb_decl_type_t type,
	const char*     decl_name,
	const char*     text_utf8,
	uint32_t        len )
{
#if !defined(_WIN32)
	( void )ctx; ( void )type; ( void )decl_name; ( void )text_utf8; ( void )len;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || !decl_name || decl_name[0] == '\0' ) {
		return SRB_ERR_INVALID_ARG;
	}
	uint32_t nlen = ( uint32_t )strlen( decl_name );
	uint32_t tlen = text_utf8 ? ( len ? len : ( uint32_t )strlen( text_utf8 ) ) : 0u;
	size_t total = sizeof( srb_wire_override_decl_hdr_t ) + nlen + tlen;
	if( total > SRB_MAX_PAYLOAD_BYTES ) {
		return SRB_ERR_INVALID_ARG;
	}
	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	srb_wire_override_decl_hdr_t hdr;
	hdr.decl_type = ( uint32_t )type;
	hdr.revert    = text_utf8 ? 0u : 1u;
	hdr.name_len  = nlen;
	hdr.text_len  = tlen;
	uint8_t* p = buf;
	memcpy( p, &hdr, sizeof( hdr ) ); p += sizeof( hdr );
	memcpy( p, decl_name, nlen );     p += nlen;
	if( tlen ) {
		memcpy( p, text_utf8, tlen );
	}
	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_OVERRIDE_DECL, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_reload_image( srb_context_t* ctx, const char* image_name, int force ) {
	if( !image_name || image_name[0] == '\0' ) {
		return SRB_ERR_INVALID_ARG;
	}
	return srb_send_reload( ctx, SRB_OP_RELOAD_IMAGE, image_name, force, 0 );
}

srb_result_t srb_reload_all_images( srb_context_t* ctx, int force ) {
	return srb_send_reload( ctx, SRB_OP_RELOAD_IMAGE, "", force, 1 );
}

srb_result_t srb_override_image_rgba8(
	srb_context_t* ctx,
	const char*    image_name,
	uint32_t       width,
	uint32_t       height,
	const uint8_t* rgba8 )
{
#if !defined(_WIN32)
	( void )ctx; ( void )image_name; ( void )width; ( void )height; ( void )rgba8;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || !image_name || image_name[0] == '\0' ) {
		return SRB_ERR_INVALID_ARG;
	}
	if( rgba8 && ( width == 0 || height == 0 ) ) {
		return SRB_ERR_INVALID_ARG;
	}
	uint32_t nlen = ( uint32_t )strlen( image_name );
	size_t pix_bytes = rgba8 ? ( ( size_t )width * ( size_t )height * 4u ) : 0u;
	size_t total = sizeof( srb_wire_override_image_hdr_t ) + nlen + pix_bytes;
	if( total > SRB_MAX_PAYLOAD_BYTES ) {
		return SRB_ERR_INVALID_ARG;
	}
	uint8_t* buf = ( uint8_t* )malloc( total );
	if( !buf ) {
		return SRB_ERR_OUT_OF_MEMORY;
	}
	srb_wire_override_image_hdr_t hdr;
	hdr.width    = width;
	hdr.height   = height;
	hdr.revert   = rgba8 ? 0u : 1u;
	hdr.name_len = nlen;
	uint8_t* p = buf;
	memcpy( p, &hdr, sizeof( hdr ) ); p += sizeof( hdr );
	memcpy( p, image_name, nlen );    p += nlen;
	if( pix_bytes ) {
		memcpy( p, rgba8, pix_bytes );
	}
	srb_result_t res = srb_send_and_recv( ctx, SRB_OP_OVERRIDE_IMAGE, buf, ( uint32_t )total, NULL, NULL );
	free( buf );
	return res;
#endif
}

srb_result_t srb_render_frame(
	srb_context_t*      ctx,
	const srb_camera_t* cam,
	uint32_t            flags,
	srb_frame_desc_t*   out_frame )
{
#if !defined(_WIN32)
	( void )ctx; ( void )cam; ( void )flags; ( void )out_frame;
	return SRB_ERR_INTERNAL;
#else
	if( !ctx || !cam || !out_frame ) {
		return SRB_ERR_INVALID_ARG;
	}
	memset( out_frame, 0, sizeof( *out_frame ) );

	srb_wire_render_req_t req;
	req.cam   = *cam;
	req.flags = flags;

	EnterCriticalSection( &ctx->io_cs );
	srb_msg_header_t rhdr;
	uint8_t* rbuf = NULL;
	srb_result_t res = srb_send_and_recv_locked( ctx, SRB_OP_RENDER_FRAME, &req, sizeof( req ), &rhdr, &rbuf );
	if( res != SRB_OK ) {
		LeaveCriticalSection( &ctx->io_cs );
		return res;
	}
	if( rhdr.opcode != SRB_OP_REPLY_FRAME || rhdr.payload_bytes < sizeof( srb_wire_frame_reply_t ) ) {
		srb_set_error( ctx, "Malformed frame reply from Sink bridge" );
		LeaveCriticalSection( &ctx->io_cs );
		return SRB_ERR_INTERNAL;
	}

	srb_wire_frame_reply_t rep;
	memcpy( &rep, rbuf, sizeof( rep ) );
	rep.shm_name[sizeof( rep.shm_name ) - 1] = '\0';

	res = srb_ensure_shm_mapped( ctx, rep.shm_name, rep.shm_generation, rep.shm_total_bytes );
	if( res != SRB_OK ) {
		LeaveCriticalSection( &ctx->io_cs );
		return res;
	}
	if( rep.color_offset + ( uint64_t )rep.color_pitch * rep.height > ctx->shm_size ) {
		srb_set_error( ctx, "Frame color offset out of SHM bounds" );
		LeaveCriticalSection( &ctx->io_cs );
		return SRB_ERR_INTERNAL;
	}
	if( rep.has_depth && ( rep.depth_offset + ( uint64_t )rep.depth_pitch * rep.height > ctx->shm_size ) ) {
		srb_set_error( ctx, "Frame depth offset out of SHM bounds" );
		LeaveCriticalSection( &ctx->io_cs );
		return SRB_ERR_INTERNAL;
	}

	out_frame->width            = rep.width;
	out_frame->height           = rep.height;
	out_frame->color_pitch      = rep.color_pitch;
	out_frame->depth_pitch      = rep.depth_pitch;
	out_frame->color_ptr        = ctx->shm_base + rep.color_offset;
	out_frame->depth_ptr        = rep.has_depth ? ( ctx->shm_base + rep.depth_offset ) : NULL;
	out_frame->effective_z_near = rep.effective_z_near;
	out_frame->jitter_px[0]     = rep.jitter_px[0];
	out_frame->jitter_px[1]     = rep.jitter_px[1];
	out_frame->reversed_z       = rep.reversed_z;
	out_frame->top_down         = rep.top_down;
	out_frame->frame_seq        = rep.frame_seq;
	out_frame->gpu_time_us      = rep.gpu_time_us;
	out_frame->num_lights       = rep.num_lights;
	out_frame->num_draws        = rep.num_draws;
	LeaveCriticalSection( &ctx->io_cs );
	return SRB_OK;
#endif
}
