#include "ovrt.h"

#include <openvino/c/openvino.h>
#include <stdio.h>
#include <string.h>

static ov_core_t *core;
static char device_list[128];

static bool check(ov_status_e s, const char *what)
{
    if (s == OK) return true;
    fprintf(stderr, "OpenVINO: %s failed: %s\n", what, ov_get_last_err_msg());
    return false;
}

bool ovrt_init(const char *cache_dir)
{
    if (!check(ov_core_create(&core), "core")) return false;
    /* Cache compiled GPU kernels (seconds to build); CPU compiles in well
     * under a second and its cache entries would duplicate the weights. */
    if (cache_dir) ov_core_set_property(core, "GPU", ov_property_key_cache_dir, cache_dir);
    ov_available_devices_t devs;
    if (ov_core_get_available_devices(core, &devs) == OK) {
        for (size_t i = 0; i < devs.size; ++i) {
            strncat(device_list, devs.devices[i], sizeof(device_list) - strlen(device_list) - 2);
            strcat(device_list, " ");
        }
        ov_available_devices_free(&devs);
    }
    return true;
}

void ovrt_close(void)
{
    if (core) ov_core_free(core);
    core = NULL;
}

const char *ovrt_devices(void) { return device_list; }

bool ovrt_has(const char *device)
{
    char needle[24];
    snprintf(needle, sizeof(needle), "%s ", device);
    return strstr(device_list, needle) != NULL;
}

bool net_load(struct net *n, const char *xml, const char *device, const char *precision, int nreq, int threads,
              int streams)
{
    memset(n, 0, sizeof(*n));
    snprintf(n->device, sizeof(n->device), "%s", device);
    ov_model_t *model = NULL;
    if (!check(ov_core_read_model(core, xml, NULL, &model), xml)) return false;
    ov_compiled_model_t *cm = NULL;
    char nthreads[16], nstreams[16];
    snprintf(nthreads, sizeof(nthreads), "%d", threads);
    snprintf(nstreams, sizeof(nstreams), "%d", streams);
    ov_status_e s;
    if (!strcmp(device, "CPU") && streams > 0 && threads > 0)
        s = ov_core_compile_model(core, model, device, 8, &cm,
                                  ov_property_key_hint_inference_precision, precision,
                                  ov_property_key_hint_performance_mode, "THROUGHPUT",
                                  ov_property_key_num_streams, nstreams,
                                  ov_property_key_inference_num_threads, nthreads);
    else if (!strcmp(device, "CPU") && streams > 0)
        s = ov_core_compile_model(core, model, device, 6, &cm,
                                  ov_property_key_hint_inference_precision, precision,
                                  ov_property_key_hint_performance_mode, "THROUGHPUT",
                                  ov_property_key_num_streams, nstreams);
    else if (!strcmp(device, "CPU") && threads > 0)
        s = ov_core_compile_model(core, model, device, 4, &cm,
                                  ov_property_key_hint_inference_precision, precision,
                                  ov_property_key_inference_num_threads, nthreads);
    else if (!strcmp(device, "NPU"))
        s = ov_core_compile_model(core, model, device, 0, &cm);
    else
        s = ov_core_compile_model(core, model, device, 2, &cm, ov_property_key_hint_inference_precision, precision);
    ov_model_free(model);
    if (!check(s, "compile")) return false;
    n->compiled = cm;
    size_t ni = 0, no = 0;
    ov_compiled_model_inputs_size(cm, &ni);
    ov_compiled_model_outputs_size(cm, &no);
    n->ninputs = (int)ni;
    n->noutputs = (int)no;
    n->nreq = nreq < 1 ? 1 : nreq > NET_MAX_REQ ? NET_MAX_REQ : nreq;
    for (int i = 0; i < n->nreq; ++i)
        if (!check(ov_compiled_model_create_infer_request(cm, (ov_infer_request_t **)&n->req[i]), "request"))
            return false;
    return true;
}

static bool bind(struct net *n, int req, int index, float *data, int rank, const int64_t *dims, bool input)
{
    ov_shape_t shape;
    ov_tensor_t *t = NULL;
    if (!check(ov_shape_create(rank, dims, &shape), "shape")) return false;
    bool ok = check(ov_tensor_create_from_host_ptr(F32, shape, data, &t), "tensor");
    ov_shape_free(&shape);
    if (!ok) return false;
    ov_infer_request_t *r = n->req[req];
    ok = input ? check(ov_infer_request_set_input_tensor_by_index(r, index, t), "set input")
               : check(ov_infer_request_set_output_tensor_by_index(r, index, t), "set output");
    ov_tensor_free(t);
    return ok;
}

bool net_set_input(struct net *n, int req, int index, float *data, int rank, const int64_t *dims)
{
    return bind(n, req, index, data, rank, dims, true);
}

bool net_set_output(struct net *n, int req, int index, float *data, int rank, const int64_t *dims)
{
    return bind(n, req, index, data, rank, dims, false);
}

bool net_start(struct net *n, int req) { return check(ov_infer_request_start_async(n->req[req]), "start"); }
bool net_wait(struct net *n, int req) { return check(ov_infer_request_wait(n->req[req]), "wait"); }
bool net_run(struct net *n, int req) { return check(ov_infer_request_infer(n->req[req]), "infer"); }

void net_free(struct net *n)
{
    for (int i = 0; i < n->nreq; ++i) if (n->req[i]) ov_infer_request_free(n->req[i]);
    if (n->compiled) ov_compiled_model_free(n->compiled);
    memset(n, 0, sizeof(*n));
}
