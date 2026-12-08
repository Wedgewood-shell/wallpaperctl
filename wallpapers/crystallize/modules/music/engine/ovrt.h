#ifndef OVRT_H
#define OVRT_H

/* Thin OpenVINO C API wrapper: compile an IR once, run requests on host
 * buffers. Each `struct net` owns one compiled model and `nreq` requests. */

#include <stdbool.h>
#include <stdint.h>

#define NET_MAX_IO 4
#define NET_MAX_REQ 4

struct ov_core;
struct net {
    void *compiled;
    void *req[NET_MAX_REQ];
    int nreq, ninputs, noutputs;
    char device[16];
};

bool ovrt_init(const char *cache_dir);
void ovrt_close(void);
const char *ovrt_devices(void); /* e.g. "CPU GPU NPU" */
bool ovrt_has(const char *device);

/* precision: "f32" or "f16"; threads: CPU inference threads (0 = default).
 * streams > 0 on the CPU: throughput mode with that many parallel streams
 * (use one request per stream). */
bool net_load(struct net *n, const char *xml, const char *device, const char *precision, int nreq, int threads,
              int streams);
/* Bind host buffers (no copies). dims: rank, then sizes. */
bool net_set_input(struct net *n, int req, int index, float *data, int rank, const int64_t *dims);
bool net_set_output(struct net *n, int req, int index, float *data, int rank, const int64_t *dims);
bool net_start(struct net *n, int req);
bool net_wait(struct net *n, int req);
bool net_run(struct net *n, int req);
void net_free(struct net *n);

#endif
