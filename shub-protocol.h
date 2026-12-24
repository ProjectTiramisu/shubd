/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef SHUB_PROTOCOL_H
#define SHUB_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define TL_PAYLOAD_MAX 1024
#define TL_BODY_MAX (TL_PAYLOAD_MAX + 14)
#define TL_WIRE_MAX (2 * TL_BODY_MAX + 4)

enum tl_flag {
	TL_PACKET_ACK = 1 << 0,
	TL_RELIABLE = 1 << 1,
	TL_RELIABLE_ACK = 1 << 2,
	TL_RELIABLE_NACK = 1 << 3,
	TL_SIZE_HIGH = 1 << 6,
	TL_FLAGS_HIGH = 1 << 7,
	TL_INTERNAL = 1 << 8,
	TL_IGNORE_SEQUENCE = 1 << 9,
};

struct tl_frame {
	uint8_t sequence;
	uint16_t flags;
	uint8_t detail[10];
	const uint8_t *payload;
	size_t length;
};

struct tl_parser {
	uint8_t body[TL_BODY_MAX];
	size_t used;
	bool in_frame;
	bool escaped;
};

struct patch {
	uint8_t *blob;
	size_t length;
	uint32_t asic;
	uint32_t level;
	uint32_t post_level;
	uint32_t entry;
	uint8_t type;
	size_t records;
};

uint16_t read_le16(const uint8_t *p);
uint32_t read_le32(const uint8_t *p);
void put_le16(uint8_t *p, uint16_t value);
void put_le32(uint8_t *p, uint32_t value);
size_t tl_encode(uint8_t wire[TL_WIRE_MAX], const struct tl_frame *frame);
bool tl_feed(struct tl_parser *parser, uint8_t byte, struct tl_frame *frame);
size_t rpc_encode(uint8_t out[TL_PAYLOAD_MAX], uint16_t id,
		  const uint8_t *data, size_t size);
bool rpc_take(const uint8_t **data, size_t *size, uint16_t *id, size_t *length);
const char *patch_load(FILE *file, struct patch *patch);
size_t patch_rpc(const struct patch *patch, size_t *offset,
		 uint8_t out[TL_PAYLOAD_MAX]);

#endif
