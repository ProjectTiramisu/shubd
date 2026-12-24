// SPDX-License-Identifier: BSD-2-Clause
#include "shub-protocol.h"

#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void check_sync_frame(void)
{
	static const uint8_t expected[] = {
		0xb0, 0x00, 0x00, 0x02, 0x80, 0x03, 0x00, 0x00,
		0x00, 0x01, 0xb1, 0xb0, 0x01,
	};
	const uint8_t request[] = { 0, 1 };
	const struct tl_frame tx = {
		.flags = TL_INTERNAL | TL_IGNORE_SEQUENCE, .payload = request,
		.length = sizeof(request),
	};
	struct tl_parser parser = {0};
	struct tl_frame rx = {0};
	uint8_t wire[TL_WIRE_MAX];
	size_t length = tl_encode(wire, &tx);

	assert(length == sizeof(expected));
	assert(!memcmp(wire, expected, length));
	for (size_t i = 0; i < length; i++)
		assert(tl_feed(&parser, wire[i], &rx) == (i == length - 1));
	assert(rx.length == sizeof(request));
	assert((rx.flags & (TL_INTERNAL | TL_IGNORE_SEQUENCE)) == tx.flags);
	assert(!memcmp(rx.payload, request, sizeof(request)));

	wire[10] ^= 1;
	for (size_t i = 0; i < length; i++)
		assert(!tl_feed(&parser, wire[i], &rx));
}

static void check_large_rpc(void)
{
	uint8_t args[1002], rpc[TL_PAYLOAD_MAX], wire[TL_WIRE_MAX];
	struct tl_frame tx = { .flags = TL_RELIABLE, .sequence = 0x11, .payload = rpc };
	struct tl_frame rx = {0};
	struct tl_parser parser = {0};
	uint16_t id;
	size_t length;

	memset(args, 0xb0, sizeof(args));
	put_le16(args, 1000);
	tx.detail[1] = 0x13;
	tx.length = rpc_encode(rpc, 0x20, args, sizeof(args));
	length = tl_encode(wire, &tx);
	for (size_t i = 0; i < length; i++)
		assert(tl_feed(&parser, wire[i], &rx) == (i == length - 1));
	assert(rx.sequence == tx.sequence && rx.detail[1] == tx.detail[1]);
	assert(rx.length == tx.length && rx.flags & TL_SIZE_HIGH);
	assert(rpc_take(&rx.payload, &rx.length, &id, &length));
	assert(id == 0x20 && length == sizeof(args));
	assert(!memcmp(rx.payload, args, length));
}

static void check_patch(const char *path)
{
	FILE *file = fopen(path, "rb");
	struct patch patch;
	uint8_t rpc[TL_PAYLOAD_MAX];
	size_t offset = 0, records = 0, length, remaining;
	const uint8_t *body;
	uint16_t id;
	const char *error;

	assert(file);
	error = patch_load(file, &patch);
	fclose(file);
	assert(!error);
	assert(patch.asic == 0x4774a1 && patch.entry == 0x00800001);
	assert(patch.level == 0 && patch.post_level == 1 && patch.records == 547);
	while (offset < patch.length) {
		remaining = patch_rpc(&patch, &offset, rpc);
		body = rpc;
		assert(rpc_take(&body, &remaining, &id, &length));
		assert(length == remaining);
		if (!records)
			assert(id == 0x37 && length == 20);
		else
			assert(id == 5 && length >= 7 && read_le16(body + 4) == length - 6);
		records++;
	}
	assert(records == patch.records);
	free(patch.blob);
}

int main(int argc, char **argv)
{
	check_sync_frame();
	check_large_rpc();
	if (argc == 2)
		check_patch(argv[1]);
	puts("shub protocol checks passed");
	return 0;
}
