#include "mpv_dyn.h"

#ifndef P100_WINDOWS

#include <cstdlib>
#include <dlfcn.h>

namespace
{

struct Api
{
    void *lib = nullptr;
    decltype(&::mpv_create) create = nullptr;
    decltype(&::mpv_destroy) destroy = nullptr;
    decltype(&::mpv_terminate_destroy) terminate_destroy = nullptr;
    decltype(&::mpv_initialize) initialize = nullptr;
    decltype(&::mpv_set_option_string) set_option_string = nullptr;
    decltype(&::mpv_command_async) command_async = nullptr;
    decltype(&::mpv_set_property) set_property = nullptr;
    decltype(&::mpv_set_property_string) set_property_string = nullptr;
    decltype(&::mpv_get_property) get_property = nullptr;
    decltype(&::mpv_get_property_string) get_property_string = nullptr;
    decltype(&::mpv_observe_property) observe_property = nullptr;
    decltype(&::mpv_wait_event) wait_event = nullptr;
    decltype(&::mpv_free) free = nullptr;
    decltype(&::mpv_free_node_contents) free_node_contents = nullptr;
    decltype(&::mpv_error_string) error_string = nullptr;
    decltype(&::mpv_client_api_version) client_api_version = nullptr;
    decltype(&::mpv_render_context_create) render_context_create = nullptr;
    decltype(&::mpv_render_context_free) render_context_free = nullptr;
    decltype(&::mpv_render_context_set_update_callback) render_context_set_update_callback =
        nullptr;
    decltype(&::mpv_render_context_update) render_context_update = nullptr;
    decltype(&::mpv_render_context_render) render_context_render = nullptr;
    decltype(&::mpv_render_context_report_swap) render_context_report_swap = nullptr;
};

Api load_api()
{
    Api a;
    // The AppImage launcher pins its bundled libmpv explicitly; otherwise use
    // whichever soname the host distribution provides.
    if (const char *pinned = std::getenv("P100_MPV_LIB"))
    {
        if (*pinned)
            a.lib = dlopen(pinned, RTLD_NOW | RTLD_LOCAL);
    }
    const char *names[] = {
        "libmpv.so.2",
        "libmpv.so.1",
        "libmpv.so",
    };
    if (!a.lib)
    {
        for (const char *name : names)
        {
            a.lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (a.lib)
                break;
        }
    }
    if (!a.lib)
        return a;

#define CF_LOAD(field, sym) \
    a.field = reinterpret_cast<decltype(&::sym)>(dlsym(a.lib, #sym))
    CF_LOAD(create, mpv_create);
    CF_LOAD(destroy, mpv_destroy);
    CF_LOAD(terminate_destroy, mpv_terminate_destroy);
    CF_LOAD(initialize, mpv_initialize);
    CF_LOAD(set_option_string, mpv_set_option_string);
    CF_LOAD(command_async, mpv_command_async);
    CF_LOAD(set_property, mpv_set_property);
    CF_LOAD(set_property_string, mpv_set_property_string);
    CF_LOAD(get_property, mpv_get_property);
    CF_LOAD(get_property_string, mpv_get_property_string);
    CF_LOAD(observe_property, mpv_observe_property);
    CF_LOAD(wait_event, mpv_wait_event);
    CF_LOAD(free, mpv_free);
    CF_LOAD(free_node_contents, mpv_free_node_contents);
    CF_LOAD(error_string, mpv_error_string);
    CF_LOAD(client_api_version, mpv_client_api_version);
    CF_LOAD(render_context_create, mpv_render_context_create);
    CF_LOAD(render_context_free, mpv_render_context_free);
    CF_LOAD(render_context_set_update_callback, mpv_render_context_set_update_callback);
    CF_LOAD(render_context_update, mpv_render_context_update);
    CF_LOAD(render_context_render, mpv_render_context_render);
    CF_LOAD(render_context_report_swap, mpv_render_context_report_swap);
#undef CF_LOAD
    return a;
}

const Api &api()
{
    static const Api loaded = load_api();
    return loaded;
}

} // namespace

extern "C"
{
mpv_handle *cf_mpv_create(void)
{
    const Api &a = api();
    return a.create ? a.create() : nullptr;
}

void cf_mpv_destroy(mpv_handle *ctx)
{
    const Api &a = api();
    if (a.destroy && ctx)
        a.destroy(ctx);
}

void cf_mpv_terminate_destroy(mpv_handle *ctx)
{
    const Api &a = api();
    if (a.terminate_destroy && ctx)
        a.terminate_destroy(ctx);
}

int cf_mpv_initialize(mpv_handle *ctx)
{
    const Api &a = api();
    if (!a.initialize || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.initialize(ctx);
}

int cf_mpv_set_option_string(mpv_handle *ctx, const char *name, const char *data)
{
    const Api &a = api();
    if (!a.set_option_string || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.set_option_string(ctx, name, data);
}

int cf_mpv_command_async(mpv_handle *ctx, uint64_t reply_userdata, const char **args)
{
    const Api &a = api();
    if (!a.command_async || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.command_async(ctx, reply_userdata, args);
}

int cf_mpv_set_property(mpv_handle *ctx, const char *name, mpv_format format, void *data)
{
    const Api &a = api();
    if (!a.set_property || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.set_property(ctx, name, format, data);
}

int cf_mpv_set_property_string(mpv_handle *ctx, const char *name, const char *data)
{
    const Api &a = api();
    if (!a.set_property_string || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.set_property_string(ctx, name, data);
}

int cf_mpv_get_property(mpv_handle *ctx, const char *name, mpv_format format, void *data)
{
    const Api &a = api();
    if (!a.get_property || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.get_property(ctx, name, format, data);
}

char *cf_mpv_get_property_string(mpv_handle *ctx, const char *name)
{
    const Api &a = api();
    if (!a.get_property_string || !ctx)
        return nullptr;
    return a.get_property_string(ctx, name);
}

int cf_mpv_observe_property(mpv_handle *mpv, uint64_t reply_userdata, const char *name,
                            mpv_format format)
{
    const Api &a = api();
    if (!a.observe_property || !mpv)
        return MPV_ERROR_UNINITIALIZED;
    return a.observe_property(mpv, reply_userdata, name, format);
}

mpv_event *cf_mpv_wait_event(mpv_handle *ctx, double timeout)
{
    static mpv_event none{};
    const Api &a = api();
    if (!a.wait_event || !ctx)
        return &none;
    return a.wait_event(ctx, timeout);
}

void cf_mpv_free(void *data)
{
    const Api &a = api();
    if (a.free)
        a.free(data);
}

void cf_mpv_free_node_contents(mpv_node *node)
{
    const Api &a = api();
    if (a.free_node_contents && node)
        a.free_node_contents(node);
}

const char *cf_mpv_error_string(int error)
{
    const Api &a = api();
    return a.error_string ? a.error_string(error) : "libmpv is not available";
}

unsigned long cf_mpv_client_api_version(void)
{
    const Api &a = api();
    return a.client_api_version ? a.client_api_version() : 0;
}

int cf_mpv_render_context_create(mpv_render_context **res, mpv_handle *mpv,
                                 mpv_render_param *params)
{
    const Api &a = api();
    if (!a.render_context_create || !res || !mpv)
        return MPV_ERROR_UNINITIALIZED;
    return a.render_context_create(res, mpv, params);
}

void cf_mpv_render_context_free(mpv_render_context *ctx)
{
    const Api &a = api();
    if (a.render_context_free && ctx)
        a.render_context_free(ctx);
}

void cf_mpv_render_context_set_update_callback(mpv_render_context *ctx,
                                               mpv_render_update_fn callback,
                                               void *callback_ctx)
{
    const Api &a = api();
    if (a.render_context_set_update_callback && ctx)
        a.render_context_set_update_callback(ctx, callback, callback_ctx);
}

uint64_t cf_mpv_render_context_update(mpv_render_context *ctx)
{
    const Api &a = api();
    if (!a.render_context_update || !ctx)
        return 0;
    return a.render_context_update(ctx);
}

int cf_mpv_render_context_render(mpv_render_context *ctx, mpv_render_param *params)
{
    const Api &a = api();
    if (!a.render_context_render || !ctx)
        return MPV_ERROR_UNINITIALIZED;
    return a.render_context_render(ctx, params);
}

void cf_mpv_render_context_report_swap(mpv_render_context *ctx)
{
    const Api &a = api();
    if (a.render_context_report_swap && ctx)
        a.render_context_report_swap(ctx);
}
}

#endif
