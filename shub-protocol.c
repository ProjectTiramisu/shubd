// SPDX-License-Identifier: BSD-2-Clause
#include "shub-protocol.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define TL_ESCAPE 0xb0

uint16_t read_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

uint32_t read_le32(const uint8_t *p)
{
	return read_le16(p) | (uint32_t)read_le16(p + 2) << 16;
}

void put_le16(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

void put_le32(uint8_t *p, uint32_t value)
{
	put_le16(p, (uint16_t)value);
	put_le16(p + 2, (uint16_t)(value >> 16));
}

static uint8_t crc8(uint8_t crc, const uint8_t *p, size_t size)
{
	while (size--) {
		crc ^= *p++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (uint8_t)((crc << 1) ^ ((crc & 0x80) ? 0x4d : 0));
	}
	return crc;
}

static uint8_t frame_crc(const uint8_t *body, size_t length)
{
	uint8_t crc = crc8(0, body + 1, length - 1);
	return (uint8_t)((crc << 4) | (crc >> 4));
}

size_t tl_encode(uint8_t wire[TL_WIRE_MAX], const struct tl_frame *frame)
{
	uint8_t body[TL_BODY_MAX];
	size_t size = 0, used = 0;
	uint16_t flags = frame->flags;

	if (frame->length > TL_PAYLOAD_MAX || flags & ~0x33f)
		return 0;
	if (frame->length >= 256)
		flags |= TL_SIZE_HIGH;
	if (flags >> 8)
		flags |= TL_FLAGS_HIGH;
	body[size++] = frame->sequence;
	body[size++] = (uint8_t)frame->length;
	body[size++] = (uint8_t)flags;
	for (unsigned bit = 0; bit < 10; bit++) {
		if (!(flags & (1u << bit)))
			continue;
		if (bit == 6)
			body[size++] = (uint8_t)(frame->length >> 8);
		else if (bit == 7)
			body[size++] = (uint8_t)(flags >> 8);
		else
			body[size++] = frame->detail[bit];
	}
	if (frame->length)
		memcpy(body + size, frame->payload, frame->length);
	size += frame->length;
	body[size] = frame_crc(body, size);
	size++;

	wire[used++] = TL_ESCAPE;
	wire[used++] = 0;
	for (size_t i = 0; i < size; i++) {
		uint8_t byte = body[i];

		switch (byte) {
		case TL_ESCAPE: wire[used++] = TL_ESCAPE; byte = 3; break;
		case 0x11: wire[used++] = TL_ESCAPE; byte = 4; break;
		case 0x13: wire[used++] = TL_ESCAPE; byte = 5; break;
		}
		wire[used++] = byte;
	}
	wire[used++] = TL_ESCAPE;
	wire[used++] = 1;
	return used;
}

static bool tl_decode(const uint8_t *body, size_t size, struct tl_frame *frame)
{
	size_t offset = 3;

	if (size < 4 || body[size - 1] != frame_crc(body, size - 1))
		return false;
	*frame = (struct tl_frame){
		.sequence = body[0], .flags = body[2], .length = body[1],
	};
	for (unsigned bit = 0; bit < 10; bit++) {
		if (!(frame->flags & (1u << bit)))
			continue;
		if (offset >= size - 1)
			return false;
		frame->detail[bit] = body[offset++];
		if (bit == 6)
			frame->length |= (size_t)frame->detail[bit] << 8;
		if (bit == 7)
			frame->flags |= (uint16_t)(frame->detail[bit] << 8);
	}
	frame->payload = body + offset;
	return !(frame->flags & ~0x3ff) && frame->length == size - 1 - offset;
}

bool tl_feed(struct tl_parser *parser, uint8_t byte, struct tl_frame *frame)
{
	if (byte == 0x11 || byte == 0x13)
		return false;
	if (parser->escaped) {
		parser->escaped = false;
		if (byte == 0) {
			parser->used = 0;
			parser->in_frame = true;
			return false;
		}
		if (!parser->in_frame)
			return false;
		switch (byte) {
		case 1:
			parser->in_frame = false;
			return tl_decode(parser->body, parser->used, frame);
		case 3: byte = TL_ESCAPE; break;
		case 4: byte = 0x11; break;
		case 5: byte = 0x13; break;
		default:
			parser->in_frame = false;
			parser->escaped = byte == TL_ESCAPE;
			return false;
		}
	} else if (byte == TL_ESCAPE) {
		parser->escaped = true;
		return false;
	}
	if (parser->in_frame && parser->used < sizeof(parser->body))
		parser->body[parser->used++] = byte;
	else
		parser->in_frame = false;
	return false;
}

size_t rpc_encode(uint8_t out[TL_PAYLOAD_MAX], uint16_t id,
		  const uint8_t *data, size_t size)
{
	size_t offset = 0;
	size_t header = 2 + (id >= 128) + (size >= 128);

	if (id > 0x7fff || size > TL_PAYLOAD_MAX - header)
		return 0;
	if (id >= 128)
		out[offset++] = (uint8_t)(0x80 | (id >> 8));
	out[offset++] = (uint8_t)id;
	if (size >= 128)
		out[offset++] = (uint8_t)(0x80 | (size >> 8));
	out[offset++] = (uint8_t)size;
	if (size)
		memcpy(out + offset, data, size);
	return offset + size;
}

static bool take_uint(const uint8_t **data, size_t *size, uint16_t *value)
{
	if (!*size)
		return false;
	*value = *(*data)++;
	--*size;
	if (*value & 0x80) {
		if (!*size)
			return false;
		*value = (uint16_t)(((*value & 0x7f) << 8) | *(*data)++);
		--*size;
	}
	return true;
}

bool rpc_take(const uint8_t **data, size_t *size, uint16_t *id, size_t *length)
{
	uint16_t value;

	if (!take_uint(data, size, id) || !take_uint(data, size, &value) ||
	    value > *size)
		return false;
	*length = value;
	return true;
}

static bool take_tag(FILE *file, const char *tag)
{
	int c;

	do {
		c = fgetc(file);
	} while (isspace(c));
	if (c != '<')
		return false;
	while (*tag)
		if (fgetc(file) != *tag++)
			return false;
	return fgetc(file) == '=';
}

static bool field(FILE *file, const char *tag, char *out, size_t capacity)
{
	int c;
	size_t length = 0;

	if (!take_tag(file, tag))
		return false;
	while ((c = fgetc(file)) != '>') {
		if (c == EOF || c == 0 || length == capacity)
			return false;
		out[length++] = (char)c;
	}
	return true;
}

static bool number(FILE *file, const char *tag, unsigned base, uint32_t *out)
{
	char text[33] = {0};
	char *end;
	unsigned long long value;

	if (!field(file, tag, text, sizeof(text) - 1) || !isdigit((unsigned char)text[0]))
		return false;
	value = strtoull(text, &end, (int)base);
	if (*end || value > UINT32_MAX)
		return false;
	*out = (uint32_t)value;
	return true;
}

static int hex_digit(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c = tolower(c);
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool read_blob(FILE *file, struct patch *patch)
{
	int c, high = -1;
	size_t used = 0;

	if (!take_tag(file, "Blob"))
		return false;
	while ((c = fgetc(file)) != '>') {
		int digit;

		if (isspace(c))
			continue;
		digit = hex_digit(c);
		if (digit < 0 || used == patch->length)
			return false;
		if (high < 0) {
			high = digit;
		} else {
			patch->blob[used++] = (uint8_t)(high << 4 | digit);
			high = -1;
		}
	}
	return high < 0 && used == patch->length;
}

size_t patch_rpc(const struct patch *patch, size_t *offset,
		 uint8_t out[TL_PAYLOAD_MAX])
{
	uint8_t body[TL_PAYLOAD_MAX];
	size_t available = patch->length - *offset;
	const uint8_t *record = patch->blob + *offset;
	size_t length, size;

	if (available < 3)
		return 0;
	length = read_le16(record + 1);
	if (length > available - 3)
		return 0;
	switch (record[0]) {
	case 0xf1:
		if (length < 5 || length > TL_PAYLOAD_MAX - 6)
			return 0;
		memcpy(body, record + 3, 4);
		put_le16(body + 4, (uint16_t)(length - 4));
		memcpy(body + 6, record + 7, length - 4);
		size = rpc_encode(out, 5, body, length + 2);
		break;
	case 0xf4:
		if (length < 4 || length > 20 || length % 4)
			return 0;
		memset(body, 0, 20);
		memcpy(body, record + 3, length);
		size = rpc_encode(out, 0x37, body, 20);
		break;
	default:
		return 0;
	}
	*offset += 3 + length;
	return size;
}

const char *patch_load(FILE *file, struct patch *patch)
{
	uint32_t format, length, expected_crc, change;
	uint8_t customer[32] = {0}, name[32] = {0}, metadata[28];
	char type[32] = {0};
	uint8_t crc;
	const char *error;

	*patch = (struct patch){0};
	if (!number(file, "FormatVersion", 16, &format) ||
	    (format != 0x10001 && format != 0x10003) ||
	    !number(file, "Crc", 10, &expected_crc) || expected_crc > 255 ||
	    !number(file, "BlobLength", 10, &length) || !length ||
	    length > 16u * 1024 * 1024 ||
	    !number(file, "AsicVersion", 16, &patch->asic) ||
	    !number(file, "ChangeList", 10, &change) ||
	    !number(file, "PatchLevel", 10, &patch->level) ||
	    !number(file, "PostPatchLevel", 10, &patch->post_level) ||
	    (format == 0x10003 &&
	     !field(file, "CustomerVersion", (char *)customer, sizeof(customer))) ||
	    !field(file, "Name", (char *)name, sizeof(name)) ||
	    !field(file, "Type", type, sizeof(type) - 1) || !type[0] ||
	    !number(file, "PatchAddress", 16, &patch->entry))
		return "invalid or unsupported patch header";
	patch->length = length;
	patch->type = (uint8_t)type[0];
	patch->blob = malloc(patch->length);
	if (!patch->blob)
		return "cannot allocate patch buffer";
	error = "invalid patch blob";
	if (!read_blob(file, patch))
		goto invalid;
	put_le32(metadata, length);
	put_le32(metadata + 4, patch->asic);
	put_le32(metadata + 8, change);
	put_le32(metadata + 12, patch->level);
	put_le32(metadata + 16, patch->post_level);
	put_le32(metadata + 20, patch->type);
	put_le32(metadata + 24, patch->entry);
	crc = crc8(0, metadata, sizeof(metadata));
	if (format == 0x10003)
		crc = crc8(crc, customer, sizeof(customer));
	crc = crc8(crc, name, sizeof(name));
	error = "patch CRC mismatch";
	if (crc8(crc, patch->blob, patch->length) != expected_crc)
		goto invalid;
	error = "invalid or unsupported patch record (expected f1 or f4)";
	for (size_t offset = 0; offset < patch->length; patch->records++) {
		uint8_t rpc[TL_PAYLOAD_MAX];

		if (!patch_rpc(patch, &offset, rpc))
			goto invalid;
	}
	return NULL;

invalid:
	free(patch->blob);
	patch->blob = NULL;
	return error;
}
