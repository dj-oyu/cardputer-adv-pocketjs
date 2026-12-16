#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TRIAL_HEADER 12u
#define TRIAL_CHUNK 96u
#define TRIAL_LIMIT 8192u
enum { TRIAL_BEGIN=1, TRIAL_DATA, TRIAL_RUN, TRIAL_ACK=0x80 };
enum { TRIAL_OK=0, TRIAL_NOT_ARMED, TRIAL_BAD, TRIAL_BUSY, TRIAL_MEMORY, TRIAL_EVAL_ERROR };

typedef struct {
    char *source;
    size_t size, used;
    uint32_t session, crc;
    uint64_t deadline_ms;
} usb_js_trial_t;

void usb_js_trial_arm(usb_js_trial_t *trial, uint64_t now_ms);
void usb_js_trial_close(usb_js_trial_t *trial);
bool usb_js_trial_active(usb_js_trial_t *trial, uint64_t now_ms);
// UI-task only. Successful RUN transfers ownership to *source.
uint8_t usb_js_trial_handle(usb_js_trial_t *trial, uint64_t now_ms,
                           const uint8_t *body, size_t len, char **source, size_t *size);
