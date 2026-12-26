#pragma once

#include <stddef.h>
#include <stdint.h>
#include "proto.h"

/* One protocol task owns one request until the reply is fully written. All
 * command inputs must be consumed before composing response text at +16.
 * No handler may retain a pointer into this workspace after returning. */
#define REPLY_DATA_MAX (PROTO_MAX_PAYLOAD - 4)
#define TXT_CAP REPLY_DATA_MAX

static inline uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

void proto_reply(uint8_t cmd, uint8_t seq, int32_t status, const void *data, size_t len);
void proto_commit_reply(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, int32_t status);

bool proto_safe_name(const char *n);
void proto_norm_name(char *dst, size_t cap, const uint8_t *src, size_t len);

bool proto_preview_ready(void);
bool proto_preview_active(void);
void proto_preview_expire(int64_t now_ms);
int32_t proto_preview_command(uint8_t cmd, const uint8_t *p, uint32_t len);

bool proto_upload_active(void);
void proto_upload_expire(int64_t now_ms);
void proto_upload_command(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len);
void proto_device_command(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, char *txt);
void proto_gallery_command(uint8_t cmd, uint8_t seq, const uint8_t *p, uint32_t len, char *txt);
