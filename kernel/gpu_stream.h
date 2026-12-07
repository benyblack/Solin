#ifndef SOLIN_GPU_STREAM_H
#define SOLIN_GPU_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define GPU_MAILBOX_BYTES (4ul * 1024 * 1024)
void gpu_stream_init(uintptr_t base);
size_t gpu_stream_reserved(void);
void gpu_stream_release(unsigned slot);
long gpu_stream_io(unsigned slot, unsigned op, void *data, size_t count);
uint32_t gpu_stream_session(unsigned slot, bool compositor);
bool gpu_stream_alive(uint32_t session);

#endif
