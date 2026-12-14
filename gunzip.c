/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <zlib.h>
#include "payload.h"

static voidpf arena_alloc(voidpf opaque, uInt count, uInt size)
{
	unsigned *used = opaque;
	unsigned aligned = (*used + 15) & ~15u;
	if (!size || count > (INFLATE_ARENA_SIZE - aligned) / size)
		return NULL;
	*used = aligned + count * size;
	return (void *)(INFLATE_ARENA + aligned);
}

static void arena_free(voidpf opaque, voidpf addr)
{
	(void)opaque;
	(void)addr;
}

int falcon_gunzip(const void *src, unsigned length, void *dest, unsigned capacity)
{
	unsigned used = 0;
	z_stream stream = {
		.next_in = (Bytef *)src, .avail_in = length,
		.next_out = dest, .avail_out = capacity,
		.zalloc = arena_alloc, .zfree = arena_free, .opaque = &used
	};
	if (inflateInit2(&stream, 31) != Z_OK)
		return -1;
	int status = inflate(&stream, Z_FINISH);
	inflateEnd(&stream);
	if (status != Z_STREAM_END || stream.avail_in || !stream.total_out)
		return -1;
	return (int)stream.total_out;
}
