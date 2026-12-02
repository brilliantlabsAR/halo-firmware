/*
 * Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <lz4.h>
#include "lua.h"
#include "lauxlib.h"
#include <halo/lua_compression.h>
#include <halo/lua_service.h>
#include <halo/mem_manager.h>

LOG_MODULE_REGISTER(lua_compression, CONFIG_HALO_LOG_LEVEL);

/* LZ4 frame format (https://github.com/lz4/lz4/blob/dev/doc/lz4_Frame_format.md) */
#define LZ4F_MAGICNUMBER         0x184D2204U
#define LZ4F_MAGIC_SKIPPABLE     0x184D2A50U
#define LZ4F_MIN_HEADER_SIZE     7          /* magic + FLG + BD + HC */

#define LZ4F_FLG_VERSION_MASK    0xC0
#define LZ4F_FLG_VERSION_01      0x40
#define LZ4F_FLG_BLOCK_INDEP     BIT(5)
#define LZ4F_FLG_BLOCK_CHECKSUM  BIT(4)
#define LZ4F_FLG_CONTENT_SIZE    BIT(3)
#define LZ4F_FLG_CONTENT_CHKSUM  BIT(2)
#define LZ4F_FLG_DICT_ID         BIT(0)

#define LZ4F_BLOCK_UNCOMPRESSED  0x80000000U

/* Errors that are not errno values, kept from the original decoder */
#define LZ4F_ERR_TRUNCATED       (-20)
#define LZ4F_ERR_BAD_MAGIC       (-21)

/**
 * @brief Compression callback state
 */
static struct {
	int callback_ref;                     /* LUA_REGISTRYINDEX reference */
} decompress_state = {
	.callback_ref = LUA_NOREF,
};

/* Per-call context threaded through decompress_lz4 to the block callback */
struct decompress_ctx {
	lua_State *L;
	bool failed; /* callback raised; its error message is on the Lua stack */
};

/**
 * @brief Read 32-bit little-endian value
 */
static uint32_t read_le32(const void *src)
{
	const uint8_t *p = (const uint8_t *)src;
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | 
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/**
 * @brief Deliver one decompressed block to the Lua process_function
 *
 * frame.compression.decompress() runs on the Lua thread, so the callback
 * is invoked directly, once per block, in order. A Lua error stops the
 * decode; the message is left on the stack for the caller to re-raise.
 *
 * @return 0 to continue, -1 to stop decoding
 */
static int process_decompressed_block(void *context, void *data, size_t data_size)
{
	struct decompress_ctx *ctx = context;
	lua_State *L = ctx->L;

	if (decompress_state.callback_ref == LUA_NOREF) {
		LOG_WRN("Decompressed block but no callback registered");
		return 0;
	}

	lua_rawgeti(L, LUA_REGISTRYINDEX, decompress_state.callback_ref);
	lua_pushlstring(L, (const char *)data, data_size);

	if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
		ctx->failed = true;
		return -1;
	}

	return 0;
}

/**
 * @brief Decompress LZ4 frame data
 *
 * Decodes one or more concatenated LZ4 frames, skipping skippable frames.
 * Compressed and stored (uncompressed) blocks are supported, block and content
 * checksums are skipped (not verified), and linked blocks may refer back into
 * the previous block. Every frame must end with its end mark.
 *
 * @param dest_size Destination block size
 * @param source Compressed source data
 * @param source_size Compressed data size
 * @param callback Callback function for each decompressed block; a
 *                 non-zero return stops decoding with -ECANCELED
 * @param context Callback context
 * @return 0 on success, negative error code on failure:
 *         -20 truncated data, -21 not an LZ4 frame, -EINVAL corrupt data,
 *         -ENOTSUP unsupported frame (version or dictionary id),
 *         -ENOMEM no buffer, -ECANCELED stopped by the callback
 */
static int decompress_lz4(size_t dest_size, const void *source, size_t source_size,
                          int (*callback)(void *, void *, size_t), void *context)
{
	const uint8_t *p = source;
	const uint8_t *end = p + source_size;
	char *output = NULL;
	size_t output_size = 0;
	int status = 0;

	if (source_size < 4) {
		return LZ4F_ERR_TRUNCATED;
	}

	bool decoded_frame = false;

	while (status == 0 && p < end) {
		uint32_t magic = (end - p >= 4) ? read_le32(p) : 0;

		/* Ignore trailing bytes after a complete frame, as the lz4 tool does */
		if (decoded_frame && magic != LZ4F_MAGICNUMBER &&
		    (magic & 0xFFFFFFF0U) != LZ4F_MAGIC_SKIPPABLE) {
			LOG_WRN("Ignoring %u trailing bytes after the LZ4 frame", end - p);
			break;
		}
		if (end - p < 4) {
			status = LZ4F_ERR_TRUNCATED;
			break;
		}

		/* Skippable frame: magic, 4-byte length, user data */
		if ((magic & 0xFFFFFFF0U) == LZ4F_MAGIC_SKIPPABLE) {
			if (end - p < 8 || (size_t)(end - p - 8) < read_le32(p + 4)) {
				status = LZ4F_ERR_TRUNCATED;
				break;
			}
			p += 8 + read_le32(p + 4);
			continue;
		}

		if (magic != LZ4F_MAGICNUMBER) {
			status = LZ4F_ERR_BAD_MAGIC;
			break;
		}

		if (end - p < LZ4F_MIN_HEADER_SIZE) {
			status = LZ4F_ERR_TRUNCATED;
			break;
		}

		uint8_t flg = p[4];
		size_t header_size = LZ4F_MIN_HEADER_SIZE +
				     ((flg & LZ4F_FLG_CONTENT_SIZE) ? 8 : 0) +
				     ((flg & LZ4F_FLG_DICT_ID) ? 4 : 0);

		if ((size_t)(end - p) < header_size) {
			status = LZ4F_ERR_TRUNCATED;
			break;
		}
		if ((flg & LZ4F_FLG_VERSION_MASK) != LZ4F_FLG_VERSION_01 ||
		    (flg & LZ4F_FLG_DICT_ID)) {
			LOG_ERR("Unsupported LZ4 frame (FLG 0x%02x)", flg);
			status = -ENOTSUP;
			break;
		}

		bool linked = !(flg & LZ4F_FLG_BLOCK_INDEP);
		size_t block_checksum = (flg & LZ4F_FLG_BLOCK_CHECKSUM) ? 4 : 0;

		/* Linked blocks decode against the previous block, so keep two
		 * output buffers and alternate between them.
		 */
		size_t need = linked ? 2 * dest_size : dest_size;

		if (output_size < need) {
			halo_free(output);
			output = halo_malloc(need, HALO_MEM_REGION_AUTO);
			if (!output) {
				LOG_ERR("Failed to allocate %u bytes for decompression", need);
				output_size = 0;
				status = -ENOMEM;
				break;
			}
			output_size = need;
		}

		char *prev = NULL;
		int prev_size = 0;
		char *cur = output;
		bool ended = false;

		p += header_size;

		while (p < end) {
			if (end - p < 4) {
				break;
			}

			uint32_t word = read_le32(p);

			p += 4;

			/* End mark, then the optional content checksum */
			if (word == 0) {
				if (flg & LZ4F_FLG_CONTENT_CHKSUM) {
					if (end - p < 4) {
						break;
					}
					p += 4;
				}
				ended = true;
				break;
			}

			uint32_t block_size = word & ~LZ4F_BLOCK_UNCOMPRESSED;

			if ((size_t)(end - p) < block_size + block_checksum) {
				LOG_ERR("Block size %u exceeds remaining data", block_size);
				status = LZ4F_ERR_TRUNCATED;
				break;
			}

			int n;

			if (word & LZ4F_BLOCK_UNCOMPRESSED) {
				if (block_size > dest_size) {
					LOG_ERR("Stored block of %u bytes exceeds block_size %u",
						block_size, dest_size);
					status = -EINVAL;
					break;
				}
				memcpy(cur, p, block_size);
				n = block_size;
			} else if (linked && prev != NULL) {
				n = LZ4_decompress_safe_usingDict((const char *)p, cur, block_size,
								  dest_size, prev, prev_size);
			} else {
				n = LZ4_decompress_safe((const char *)p, cur, block_size,
							dest_size);
			}

			if (n < 0) {
				LOG_ERR("LZ4 block decode failed: %d", n);
				status = -EINVAL;
				break;
			}

			p += block_size + block_checksum;

			if (n > 0 && callback(context, cur, n) != 0) {
				status = -ECANCELED;
				break;
			}

			if (linked) {
				prev = cur;
				prev_size = n;
				cur = (cur == output) ? output + dest_size : output;
			}
		}

		if (status == 0 && !ended) {
			LOG_ERR("LZ4 frame has no end mark");
			status = LZ4F_ERR_TRUNCATED;
		}
		decoded_frame = true;
	}

	halo_free(output);
	return status;
}

/**
 * @brief Lua: frame.compression.process_function(callback)
 * 
 * Register or clear callback for decompressed data.
 * - Pass function to register callback
 * - Pass nil to clear callback
 */
static int lua_compression_process_function(lua_State *L)
{
	/* Check if clearing callback */
	if (lua_isnil(L, 1)) {
		if (decompress_state.callback_ref != LUA_NOREF) {
			luaL_unref(L, LUA_REGISTRYINDEX, decompress_state.callback_ref);
			decompress_state.callback_ref = LUA_NOREF;
		}
		LOG_DBG("Compression process function cleared");
		return 0;
	}

	/* Must be a function */
	if (!lua_isfunction(L, 1)) {
		return luaL_error(L, "expected function or nil");
	}

	/* Unref old callback if exists */
	if (decompress_state.callback_ref != LUA_NOREF) {
		luaL_unref(L, LUA_REGISTRYINDEX, decompress_state.callback_ref);
	}

	/* Store new callback */
	/* luaL_ref takes the stack top: drop any extra arguments so the
	 * function in slot 1 is what gets registered. */
	lua_settop(L, 1);
	decompress_state.callback_ref = luaL_ref(L, LUA_REGISTRYINDEX);
	LOG_DBG("Compression process function registered");
	return 0;
}

/**
 * @brief Lua: frame.compression.decompress(data, block_size)
 * 
 * Decompress LZ4 compressed data.
 * Calls process_function callback for each decompressed block.
 * 
 * @param L Lua state
 * @return 0 on success, error on failure
 */
static int lua_compression_decompress(lua_State *L)
{
	size_t data_len;
	const char *data = luaL_checklstring(L, 1, &data_len);
	lua_Integer block_size = luaL_checkinteger(L, 2);

	LOG_DBG("Compression decompress: %zu bytes, block_size %lld", data_len, block_size);

	if (block_size <= 0) {
		return luaL_error(L, "block_size must be greater than 0");
	}

	if (block_size > 1024 * 1024) {  /* 1MB limit */
		return luaL_error(L, "block_size too large (max 1MB)");
	}

	if (decompress_state.callback_ref == LUA_NOREF) {
		return luaL_error(L, "no process_function registered");
	}

	struct decompress_ctx ctx = { .L = L, .failed = false };
	int ret = decompress_lz4(block_size, data, data_len,
	                         process_decompressed_block, &ctx);

	if (ctx.failed) {
		return lua_error(L); /* process_function's error, still on the stack */
	}

	if (ret < 0) {
		return luaL_error(L, "decompression failed: %d", ret);
	}

	return 0;
}

/**
 * @brief Service lifecycle event handler
 */
static int compression_service_event_handler(halo_lua_event_t event, void *user_data)
{
	ARG_UNUSED(user_data);
	
	switch (event) {
	case HALO_LUA_EVENT_INIT:
		decompress_state.callback_ref = LUA_NOREF;
		break;
		
	case HALO_LUA_EVENT_DEINIT:
		decompress_state.callback_ref = LUA_NOREF;
		break;
		
	default:
		break;
	}
	
	return 0;
}

/* Register service with lifecycle management (always-on service) */
HALO_LUA_SERVICE_DEFINE(compression_service, compression_service_event_handler, NULL, true);

/**
 * @brief Open and register compression library with Lua VM
 */
int lua_open_compression_library(lua_State *L)
{
	/* Register service for lifecycle management */
	int ret = halo_lua_service_register(&compression_service);
	if (ret < 0 && ret != -EALREADY) {
		LOG_ERR("Failed to register compression service: %d", ret);
		return ret;
	}

	/* Get or create the global 'frame' table */
	lua_getglobal(L, "frame");
	if (lua_isnil(L, -1)) {
		lua_pop(L, 1);
		lua_newtable(L);
		lua_pushvalue(L, -1);
		lua_setglobal(L, "frame");
	}

	/* Create 'compression' subtable */
	lua_newtable(L);

	/* Register compression functions */
	lua_pushcfunction(L, lua_compression_process_function);
	lua_setfield(L, -2, "process_function");

	lua_pushcfunction(L, lua_compression_decompress);
	lua_setfield(L, -2, "decompress");

	/* Set 'compression' table in 'frame' */
	lua_setfield(L, -2, "compression");

	/* Pop frame table */
	lua_pop(L, 1);

	LOG_DBG("Compression library registered successfully");
	return 0;
}
