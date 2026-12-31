#pragma once

// Linux libmpv is loaded at runtime so one release binary works on systems
// whose libmpv soname differs (libmpv.so.1 on Ubuntu 22.04/Debian 12,
// libmpv.so.2 on Debian 13/Ubuntu 24.04). Windows still links libmpv directly.
#include <mpv/client.h>
#include <mpv/render_gl.h>

#ifndef P100_WINDOWS
extern "C"
{
mpv_handle *cf_mpv_create(void);
void cf_mpv_destroy(mpv_handle *ctx);
void cf_mpv_terminate_destroy(mpv_handle *ctx);
int cf_mpv_initialize(mpv_handle *ctx);
int cf_mpv_set_option_string(mpv_handle *ctx, const char *name, const char *data);
int cf_mpv_command_async(mpv_handle *ctx, uint64_t reply_userdata, const char **args);
int cf_mpv_set_property(mpv_handle *ctx, const char *name, mpv_format format, void *data);
int cf_mpv_set_property_string(mpv_handle *ctx, const char *name, const char *data);
int cf_mpv_get_property(mpv_handle *ctx, const char *name, mpv_format format, void *data);
char *cf_mpv_get_property_string(mpv_handle *ctx, const char *name);
int cf_mpv_observe_property(mpv_handle *mpv, uint64_t reply_userdata, const char *name,
                            mpv_format format);
mpv_event *cf_mpv_wait_event(mpv_handle *ctx, double timeout);
void cf_mpv_free(void *data);
void cf_mpv_free_node_contents(mpv_node *node);
const char *cf_mpv_error_string(int error);
unsigned long cf_mpv_client_api_version(void);

int cf_mpv_render_context_create(mpv_render_context **res, mpv_handle *mpv,
                                 mpv_render_param *params);
void cf_mpv_render_context_free(mpv_render_context *ctx);
void cf_mpv_render_context_set_update_callback(mpv_render_context *ctx,
                                               mpv_render_update_fn callback,
                                               void *callback_ctx);
uint64_t cf_mpv_render_context_update(mpv_render_context *ctx);
int cf_mpv_render_context_render(mpv_render_context *ctx, mpv_render_param *params);
void cf_mpv_render_context_report_swap(mpv_render_context *ctx);
}

#define mpv_create cf_mpv_create
#define mpv_destroy cf_mpv_destroy
#define mpv_terminate_destroy cf_mpv_terminate_destroy
#define mpv_initialize cf_mpv_initialize
#define mpv_set_option_string cf_mpv_set_option_string
#define mpv_command_async cf_mpv_command_async
#define mpv_set_property cf_mpv_set_property
#define mpv_set_property_string cf_mpv_set_property_string
#define mpv_get_property cf_mpv_get_property
#define mpv_get_property_string cf_mpv_get_property_string
#define mpv_observe_property cf_mpv_observe_property
#define mpv_wait_event cf_mpv_wait_event
#define mpv_free cf_mpv_free
#define mpv_free_node_contents cf_mpv_free_node_contents
#define mpv_error_string cf_mpv_error_string
#define mpv_client_api_version cf_mpv_client_api_version
#define mpv_render_context_create cf_mpv_render_context_create
#define mpv_render_context_free cf_mpv_render_context_free
#define mpv_render_context_set_update_callback cf_mpv_render_context_set_update_callback
#define mpv_render_context_update cf_mpv_render_context_update
#define mpv_render_context_render cf_mpv_render_context_render
#define mpv_render_context_report_swap cf_mpv_render_context_report_swap
#endif
