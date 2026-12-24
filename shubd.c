// SPDX-License-Identifier: BSD-2-Clause
#define _POSIX_C_SOURCE 200809L
#include "shub-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NS_PER_MS 1000000L
#define SSP_CHUNK 1000
#define SSP_MAX 1022

struct endpoint {
	int tty;
	int control;
	int sensor;
	struct tl_parser parser;
	uint8_t tx_sequence;
	uint8_t rx_sequence;
	uint8_t tx_reliable;
	uint8_t rx_reliable;
	uint8_t peer_packet_ack;
	uint8_t pending_packet_acks;
	uint8_t last_tx_ack;
	uint8_t sync_attempt;
	bool syncing;
	bool synchronized;
	bool waiting_ack;
	bool retry;
	bool version_received;
	bool reset;
	uint32_t asic;
	uint32_t build;
	uint32_t patch_level;
	uint16_t version_rpc;
	size_t version_length;
	char control_text[128];
	size_t control_used;
	uint8_t sensor_record[SSP_MAX + 2];
	size_t sensor_used;
};

static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
	(void)signal_number;
	stopping = 1;
}

static int64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / NS_PER_MS;
}

static void delay_ms(int milliseconds)
{
	struct timespec delay = { milliseconds / 1000,
				  (milliseconds % 1000) * NS_PER_MS };

	while (!stopping && nanosleep(&delay, &delay) < 0 && errno == EINTR)
		;
}

static int write_all(int fd, const void *data, size_t length)
{
	const uint8_t *p = data;
	int64_t deadline = now_ms() + 2000;

	while (length && !stopping) {
		ssize_t count = write(fd, p, length);

		if (count > 0) {
			p += count;
			length -= (size_t)count;
		} else if (count < 0 && errno != EINTR && errno != EAGAIN) {
			return -1;
		} else if (count == 0 || errno == EAGAIN) {
			/* ttyBCM can accept a partial write or return zero when full. */
			if (now_ms() >= deadline) {
				errno = ETIMEDOUT;
				return -1;
			}
			delay_ms(2);
		}
	}
	if (length) {
		errno = EINTR;
		return -1;
	}
	return 0;
}

static int notify(int fd, const char *message)
{
	ssize_t count;
	size_t length = strlen(message) + 1;

	do {
		count = write(fd, message, length);
	} while (count < 0 && errno == EINTR && !stopping);
	if (count == (ssize_t)length)
		return 0;
	if (count >= 0)
		errno = EIO;
	return -1;
}

static int send_frame(struct endpoint *ep, struct tl_frame *frame)
{
	uint8_t wire[TL_WIRE_MAX];
	size_t length;

	frame->sequence = ep->tx_sequence++;
	if (ep->pending_packet_acks) {
		frame->flags |= TL_PACKET_ACK;
		frame->detail[0] = ep->rx_sequence;
		ep->pending_packet_acks = 0;
	}
	length = tl_encode(wire, frame);
	if (!length) {
		errno = EINVAL;
		return -1;
	}
	return write_all(ep->tty, wire, length);
}

static int send_rpc(struct endpoint *ep, uint16_t id,
		    const uint8_t *data, size_t length)
{
	uint8_t rpc[TL_PAYLOAD_MAX];
	struct tl_frame frame = {
		.payload = rpc, .length = rpc_encode(rpc, id, data, length),
	};

	if (!frame.length) {
		errno = EINVAL;
		return -1;
	}
	return send_frame(ep, &frame);
}

static void receive_rpcs(struct endpoint *ep, const uint8_t *data, size_t size)
{
	while (size) {
		uint16_t id;
		size_t length;

		if (!rpc_take(&data, &size, &id, &length))
			return;
		if ((id == 3 && length == 12) || (id == 0x3b && length >= 22)) {
			ep->asic = read_le32(data);
			ep->build = read_le32(data + 4);
			ep->patch_level = read_le32(data + 8);
			ep->version_rpc = id;
			ep->version_length = length;
			ep->version_received = true;
		}
		data += length;
		size -= length;
	}
}

static int receive_internal(struct endpoint *ep, const uint8_t *data, size_t size)
{
	uint8_t reply[11];
	struct tl_frame frame = { .flags = TL_INTERNAL, .payload = reply, .length = 8 };

	if (size == 8 && data[0] == 1 && ep->syncing && data[1] == ep->sync_attempt) {
		ep->tx_sequence = (uint8_t)(data[2] + 1);
		ep->tx_reliable = (uint8_t)(data[4] + 1);
		ep->last_tx_ack = data[4];
		ep->rx_sequence = data[5];
		ep->rx_reliable = (uint8_t)(data[6] - 1);
		ep->synchronized = true;
		ep->syncing = false;
	}
	if (size == 1 && data[0] == 4) {
		reply[0] = 5;
		put_le16(reply + 1, TL_PAYLOAD_MAX);
		put_le16(reply + 3, TL_PAYLOAD_MAX);
		put_le16(reply + 5, 500);
		put_le16(reply + 7, 10);
		put_le16(reply + 9, 1);
		frame.length = sizeof(reply);
		return send_frame(ep, &frame);
	}
	if (size != 2 || data[0] != 0)
		return 0;

	reply[0] = 1;
	reply[1] = data[1];
	reply[2] = ep->rx_sequence;
	reply[3] = ep->peer_packet_ack;
	reply[4] = ep->rx_reliable;
	reply[5] = ep->tx_sequence;
	reply[6] = ep->tx_reliable;
	reply[7] = ep->last_tx_ack;
	return send_frame(ep, &frame);
}

static int receive_frame(struct endpoint *ep, const struct tl_frame *frame)
{
	bool deliver = true;

	ep->rx_sequence = frame->sequence;
	if (frame->flags & TL_PACKET_ACK)
		ep->peer_packet_ack = frame->detail[0];
	if (frame->length)
		ep->pending_packet_acks++;
	if (ep->waiting_ack && frame->flags & TL_RELIABLE_ACK &&
	    frame->detail[2] == ep->tx_reliable) {
		ep->last_tx_ack = ep->tx_reliable++;
		ep->waiting_ack = false;
	}
	if (ep->waiting_ack && frame->flags & TL_RELIABLE_NACK)
		ep->retry = true;
	if (frame->flags & TL_RELIABLE) {
		struct tl_frame ack = {0};
		uint8_t sequence = frame->detail[1];

		deliver = sequence == (uint8_t)(ep->rx_reliable + 1);
		if (deliver)
			ep->rx_reliable = sequence;
		ack.flags = TL_PACKET_ACK | TL_RELIABLE_ACK;
		if (!deliver && sequence != ep->rx_reliable)
			ack.flags = TL_PACKET_ACK | TL_RELIABLE_NACK;
		ack.detail[0] = frame->sequence;
		ack.detail[2] = ep->rx_reliable;
		ack.detail[3] = ep->rx_reliable;
		if (send_frame(ep, &ack) < 0)
			return -1;
	}
	if (ep->pending_packet_acks > 200) {
		struct tl_frame ack = {0};

		if (send_frame(ep, &ack) < 0)
			return -1;
	}
	if (!deliver)
		return 0;
	if (frame->flags & TL_INTERNAL)
		return receive_internal(ep, frame->payload, frame->length);
	receive_rpcs(ep, frame->payload, frame->length);
	return 0;
}

static int read_tty(struct endpoint *ep)
{
	uint8_t bytes[4096];
	ssize_t count = read(ep->tty, bytes, sizeof(bytes));

	if (count < 0)
		return errno == EINTR || errno == EAGAIN ? 0 : -1;
	for (ssize_t i = 0; i < count; i++) {
		struct tl_frame frame;

		if (tl_feed(&ep->parser, bytes[i], &frame) &&
		    receive_frame(ep, &frame) < 0)
			return -1;
	}
	return 0;
}

static int read_control(struct endpoint *ep)
{
	char bytes[256];
	ssize_t count = read(ep->control, bytes, sizeof(bytes));

	if (count < 0)
		return errno == EINTR || errno == EAGAIN ? 0 : -1;
	for (ssize_t i = 0; i < count; i++) {
		if (bytes[i] == 0 || bytes[i] == '\n') {
			ep->control_text[ep->control_used] = 0;
			if (strcmp(ep->control_text, "BBD:RESET_REQ") == 0)
				ep->reset = true;
			ep->control_used = 0;
		} else if (ep->control_used < sizeof(ep->control_text) - 1) {
			ep->control_text[ep->control_used++] = bytes[i];
		}
	}
	return 0;
}

static int send_sensor(struct endpoint *ep, const uint8_t *data, size_t length)
{
	uint8_t body[SSP_CHUNK + 2];

	while (length) {
		size_t chunk = length > SSP_CHUNK ? SSP_CHUNK : length;

		put_le16(body, (uint16_t)chunk);
		memcpy(body + 2, data, chunk);
		if (send_rpc(ep, 0x20, body, chunk + 2) < 0)
			return -1;
		data += chunk;
		length -= chunk;
	}
	return 0;
}

static int read_sensor(struct endpoint *ep)
{
	uint8_t bytes[2048];
	ssize_t count = read(ep->sensor, bytes, sizeof(bytes));

	if (count < 0)
		return errno == EINTR || errno == EAGAIN ? 0 : -1;
	for (ssize_t i = 0; i < count; i++) {
		size_t length;

		ep->sensor_record[ep->sensor_used++] = bytes[i];
		if (ep->sensor_used < 2)
			continue;
		length = read_le16(ep->sensor_record);
		if (length > SSP_MAX) {
			errno = EPROTO;
			return -1;
		}
		if (ep->sensor_used == length + 2) {
			if (send_sensor(ep, ep->sensor_record + 2, length) < 0)
				return -1;
			ep->sensor_used = 0;
		}
	}
	return 0;
}

static int pump(struct endpoint *ep, int timeout)
{
	struct pollfd fds[] = {
		{ .fd = ep->tty, .events = POLLIN },
		{ .fd = ep->control, .events = POLLIN },
		{ .fd = ep->sensor, .events = POLLIN },
	};
	int count;

	if (stopping || ep->reset)
		goto interrupted;
	count = poll(fds, sizeof(fds) / sizeof(fds[0]), timeout);
	if (count < 0 && errno != EINTR)
		return -1;
	if (count > 0) {
		for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
			if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				errno = EIO;
				return -1;
			}
		}
		if (fds[1].revents & POLLIN && read_control(ep) < 0)
			return -1;
		if (ep->reset)
			goto interrupted;
		if (fds[0].revents & POLLIN && read_tty(ep) < 0)
			return -1;
		if (fds[2].revents & POLLIN && read_sensor(ep) < 0)
			return -1;
	}
	return 0;

interrupted:
	errno = stopping ? EINTR : ECONNRESET;
	return -1;
}

static int wait_for(struct endpoint *ep, const bool *condition,
		    bool expected, int milliseconds)
{
	int64_t deadline = now_ms() + milliseconds;

	while (*condition != expected && !ep->retry) {
		int64_t remaining = deadline - now_ms();

		if (remaining <= 0)
			break;
		if (pump(ep, (int)remaining) < 0)
			return -1;
	}
	return *condition == expected ? 1 : 0;
}

static int send_reliable(struct endpoint *ep, const uint8_t *payload, size_t length)
{
	struct tl_frame frame = {
		.flags = TL_RELIABLE, .payload = payload, .length = length,
	};

	ep->waiting_ack = true;
	frame.detail[1] = ep->tx_reliable;
	for (int attempt = 0; attempt <= 10; attempt++) {
		int status;

		ep->retry = false;
		if (send_frame(ep, &frame) < 0)
			return -1;
		status = wait_for(ep, &ep->waiting_ack, false, 500);
		if (status != 0)
			return status < 0 ? -1 : 0;
	}
	errno = ETIMEDOUT;
	return -1;
}

static int autobaud(struct endpoint *ep, size_t length)
{
	uint8_t bytes[36];

	memset(bytes, 0x80, length);
	return write_all(ep->tty, bytes, length);
}

static int synchronize(struct endpoint *ep)
{
	for (unsigned baud = 0; baud <= 5; baud++) {
		if (autobaud(ep, 36) < 0)
			return -1;
		delay_ms(10);
		ep->syncing = true;
		ep->synchronized = false;
		for (uint8_t attempt = 1; attempt <= 6; attempt++) {
			uint8_t body[] = { 0, attempt };
			struct tl_frame frame = {
				.flags = TL_INTERNAL | TL_IGNORE_SEQUENCE,
				.payload = body, .length = sizeof(body),
			};
			int status;

			ep->sync_attempt = attempt;
			if (send_frame(ep, &frame) < 0)
				return -1;
			status = wait_for(ep, &ep->synchronized, true, 100);
			if (status != 0)
				return status < 0 ? -1 : 0;
		}
		ep->syncing = false;
	}
	errno = ETIMEDOUT;
	return -1;
}

static int get_version(struct endpoint *ep)
{
	const uint8_t rpc[] = { 0, 0 };

	ep->version_received = false;
	for (unsigned attempt = 0; attempt <= 5; attempt++) {
		int status;

		if (send_reliable(ep, rpc, sizeof(rpc)) < 0)
			return -1;
		ep->retry = false;
		status = wait_for(ep, &ep->version_received, true, 250);
		if (status != 0)
			return status < 0 ? -1 : 0;
	}
	errno = ETIMEDOUT;
	return -1;
}

static bool matching_asic(uint32_t patch_asic, uint32_t reported)
{
	return patch_asic == reported ||
	       (patch_asic == 0x4774a1 && reported == 0x4774a0) ||
	       (patch_asic == 0x4775b0 && (reported & 0x00ffffff) == patch_asic);
}

static bool supported_rom(uint32_t asic, uint32_t build)
{
	switch (asic) {
	case 0x4774a0:
		return build == 0x36a07;
	case 0x4775a0:
	case 0x4775a1:
		return build == 258362 || build == 258029;
	case 0x47730a20:
		return build == 0x30f55;
	case 0x47730a30:
		return build == 0x38fa1;
	default:
		if ((asic & 0x00ffffff) == 0x4775b0) {
			unsigned revision = asic >> 24;
			return revision < 8 && (0xb9u & (1u << revision));
		}
		return false;
	}
}

static int load_firmware(struct endpoint *ep, const struct patch *patch)
{
	uint8_t start[20] = {0};
	const uint8_t logging[] = { 1, 33, 0xff, 0xdf, 0xff, 0xff };

	fprintf(stderr, "shubd: synchronizing with ROM\n");
	if (synchronize(ep) < 0 || get_version(ep) < 0)
		return -1;
	fprintf(stderr, "shubd: ROM ASIC %08" PRIx32 ", build %" PRIu32
		", patch level %" PRIu32 "\n", ep->asic, ep->build, ep->patch_level);
	if (!matching_asic(patch->asic, ep->asic) ||
	    !supported_rom(ep->asic, ep->build) || ep->patch_level != patch->level) {
		fprintf(stderr, "shubd: ROM does not match the firmware patch\n");
		errno = EPROTO;
		return -1;
	}
	fprintf(stderr, "shubd: downloading %zu firmware records\n", patch->records);
	for (size_t offset = 0; offset < patch->length;) {
		uint8_t payload[TL_PAYLOAD_MAX];
		size_t length = patch_rpc(patch, &offset, payload);

		if (!length) {
			errno = EPROTO;
			return -1;
		}
		if (send_reliable(ep, payload, length) < 0)
			return -1;
	}
	if (patch->entry != UINT32_MAX) {
		bool scratch = patch->type == 'A';

		put_le32(start, patch->entry);
		if (send_rpc(ep, scratch ? 0x2e : 0x37, start, scratch ? 4 : 20) < 0)
			return -1;
		delay_ms(100);
		if (synchronize(ep) < 0)
			return -1;
	}
	if (get_version(ep) < 0)
		return -1;
	fprintf(stderr, "shubd: application version reply: ASIC %08" PRIx32
		", build %" PRIu32 ", patch level %" PRIu32 ", RPC 0x%02x, length %zu\n",
		ep->asic, ep->build, ep->patch_level, (unsigned)ep->version_rpc,
		ep->version_length);
	if (!matching_asic(patch->asic, ep->asic)) {
		fprintf(stderr, "shubd: post-launch ASIC does not match the firmware patch\n");
		errno = EPROTO;
		return -1;
	}
	return send_rpc(ep, 0x2b, logging, sizeof(logging));
}

static int set_pin(const char *device, const char *attribute, bool high)
{
	char path[4096];
	int length, fd, status, saved_errno;

	length = snprintf(path, sizeof(path), "%s/%s", device, attribute);
	if (length < 0 || (size_t)length >= sizeof(path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	status = write_all(fd, high ? "1\n" : "0\n", 2);
	saved_errno = errno;
	close(fd);
	errno = saved_errno;
	return status;
}

static int start_pins(const char *device)
{
	if (set_pin(device, "gps_pwr_en", false) < 0 ||
	    set_pin(device, "mcu_power", false) < 0)
		return -1;
	delay_ms(20);
	if (set_pin(device, "mcu_power", true) < 0 ||
	    set_pin(device, "gps_pwr_en", true) < 0)
		return -1;
	delay_ms(100);
	return 0;
}

static int run_session(const struct patch *patch, const char *device)
{
	struct endpoint ep = {
		.tty = -1, .control = -1, .sensor = -1,
		.rx_sequence = 255, .rx_reliable = 255, .last_tx_ack = 255,
	};
	const char *stage = "open /dev/ttyBCM";
	int status = -1;

	/* Claim the exclusive packet endpoint before changing board pins. */
	ep.tty = open("/dev/ttyBCM", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (ep.tty < 0)
		goto done;
	stage = "open /dev/bbd_control";
	ep.control = open("/dev/bbd_control", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (ep.control < 0)
		goto done;
	stage = "prepare sensor hub";
	if (notify(ep.control, "ESW:NOTREADY") < 0 ||
	    notify(ep.control, "BBD:PassThru=1") < 0 || start_pins(device) < 0)
		goto done;
	stage = "firmware startup";
	delay_ms(10);
	if (autobaud(&ep, 16) < 0)
		goto done;
	delay_ms(10);
	if (load_firmware(&ep, patch) < 0)
		goto done;
	stage = "open /dev/bbd_sensor";
	ep.sensor = open("/dev/bbd_sensor", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (ep.sensor < 0)
		goto done;
	stage = "signal sensor hub readiness";
	if (notify(ep.control, "BBD:PassThru=0") < 0 ||
	    notify(ep.control, "ESW:READY") < 0)
		goto done;
	fprintf(stderr, "shubd: sensor hub ready\n");
	stage = "serve sensor hub";
	while (!stopping && pump(&ep, -1) == 0)
		;
	if (ep.reset) {
		fprintf(stderr, "shubd: kernel requested a hub reset\n");
		status = 0;
	}

done:
	if (status < 0 && !stopping)
		fprintf(stderr, "shubd: %s: %s\n", stage, strerror(errno));
	if (ep.control >= 0) {
		notify(ep.control, "ESW:NOTREADY");
		close(ep.control);
	}
	if (ep.sensor >= 0)
		close(ep.sensor);
	if (ep.tty >= 0)
		close(ep.tty);
	return status;
}

int main(int argc, char **argv)
{
	const char *patch_path = "/dev/bbd_patch", *device = NULL;
	const char *error;
	struct sigaction action = { .sa_handler = stop };
	struct patch patch;
	glob_t devices = {0};
	FILE *file;
	bool check = false;
	int option, backoff = 1000;

	while ((option = getopt(argc, argv, "cp:d:h")) != -1) {
		switch (option) {
		case 'c': check = true; break;
		case 'p': patch_path = optarg; break;
		case 'd': device = optarg; break;
		case 'h':
			printf("Usage: %s [-c] [-p patch] [-d SPI-device-sysfs-dir]\n", argv[0]);
			return 0;
		default: return 2;
		}
	}
	if (optind != argc)
		return 2;
	file = fopen(patch_path, "rb");
	if (!file) {
		perror(patch_path);
		return 1;
	}
	error = patch_load(file, &patch);
	fclose(file);
	if (error) {
		fprintf(stderr, "shubd: %s: %s\n", patch_path, error);
		return 1;
	}
	fprintf(stderr, "shubd: validated %zu records, %zu bytes, ASIC %08" PRIx32
		"\n", patch.records, patch.length, patch.asic);
	if (!device && !check) {
		if (glob("/sys/bus/spi/drivers/bcm4773/spi*", 0, NULL, &devices) != 0 ||
		    devices.gl_pathc != 1) {
			fprintf(stderr, "shubd: specify the BCM4773 sysfs device with -d\n");
			globfree(&devices);
			free(patch.blob);
			return 1;
		}
		device = devices.gl_pathv[0];
	}
	sigemptyset(&action.sa_mask);
	sigaction(SIGINT, &action, NULL);
	sigaction(SIGTERM, &action, NULL);
	while (!check && !stopping) {
		int64_t start = now_ms();
		int status = run_session(&patch, device);

		if (status == 0 || now_ms() - start > 60000)
			backoff = 1000;
		delay_ms(backoff);
		if (backoff < 30000)
			backoff *= 2;
	}
	globfree(&devices);
	free(patch.blob);
	return 0;
}
