/* The Modtopia host table for Windows mods (ms_abi), written by ps5/build/gen-mod-pe-host.py from
 * third_party/modtopia/sdk/include/modtopia/modtopia.h: do not edit. 54 functions. */

static PE_MS void pe_log(MtMod * mod, int level, const char * line)
{
    pe_host->log(mod, level, line);
}

static PE_MS const char * pe_mod_id(MtMod * mod)
{
    return pe_host->mod_id(mod);
}

static PE_MS const char * pe_mod_version(MtMod * mod)
{
    return pe_host->mod_version(mod);
}

static PE_MS const char * pe_mod_dir(MtMod * mod)
{
    return pe_host->mod_dir(mod);
}

static PE_MS int pe_hook(MtMod * mod, const char * point, MtHookFn fn, void * user)
{
    if (!fn)
        return pe_host->hook(mod, point, NULL, user);
    return pe_host->hook(mod, point, pe_hook_tramp, pe_wrap(fn, user));
}

static PE_MS uint64_t pe_reg_get(MtHookCtx * ctx, int reg)
{
    return pe_host->reg_get(ctx, reg);
}

static PE_MS int pe_reg_set(MtHookCtx * ctx, int reg, uint64_t value)
{
    return pe_host->reg_set(ctx, reg, value);
}

static PE_MS int pe_vreg_get(MtHookCtx * ctx, int vreg, void * out16)
{
    return pe_host->vreg_get(ctx, vreg, out16);
}

static PE_MS int pe_vreg_set(MtHookCtx * ctx, int vreg, const void * in16)
{
    return pe_host->vreg_set(ctx, vreg, in16);
}

static PE_MS uint64_t pe_hook_address(MtHookCtx * ctx)
{
    return pe_host->hook_address(ctx);
}

static PE_MS int pe_hook_kind(MtHookCtx * ctx)
{
    return pe_host->hook_kind(ctx);
}

static PE_MS int pe_call_original(MtHookCtx * ctx)
{
    return pe_host->call_original(ctx);
}

static PE_MS int pe_mem_read(uint64_t addr, void * out, size_t n)
{
    return pe_host->mem_read(addr, out, n);
}

static PE_MS int pe_mem_write(uint64_t addr, const void * in, size_t n)
{
    return pe_host->mem_write(addr, in, n);
}

static PE_MS uint64_t pe_module_base(const char * module)
{
    return pe_host->module_base(module);
}

static PE_MS uint64_t pe_resolve(MtMod * mod, const char * name)
{
    return pe_host->resolve(mod, name);
}

static PE_MS int pe_call_guest(uint64_t addr, MtCall * regs)
{
    return pe_host->call_guest(addr, regs);
}

static PE_MS int pe_subscribe(MtMod * mod, const char * event, int priority, MtEventFn fn, void * user)
{
    if (!fn)
        return pe_host->subscribe(mod, event, priority, NULL, user);
    return pe_host->subscribe(mod, event, priority, pe_event_tramp, pe_wrap(fn, user));
}

static PE_MS int pe_post(MtMod * mod, const char * event, const void * data, uint32_t size, int cancellable)
{
    return pe_host->post(mod, event, data, size, cancellable);
}

static PE_MS int pe_config_bool(MtMod * mod, const char * key)
{
    return pe_host->config_bool(mod, key);
}

static PE_MS double pe_config_number(MtMod * mod, const char * key)
{
    return pe_host->config_number(mod, key);
}

static PE_MS const char * pe_config_string(MtMod * mod, const char * key)
{
    return pe_host->config_string(mod, key);
}

static PE_MS int pe_on_config_changed(MtMod * mod, MtConfigFn fn, void * user)
{
    if (!fn)
        return pe_host->on_config_changed(mod, NULL, user);
    return pe_host->on_config_changed(mod, pe_config_tramp, pe_wrap(fn, user));
}

static PE_MS uint64_t pe_frame(void)
{
    return pe_host->frame();
}

static PE_MS int pe_notify(MtMod * mod, const char * text, double seconds)
{
    return pe_host->notify(mod, text, seconds);
}

static PE_MS int pe_screenshot(MtMod * mod, const char * path, char * out, size_t out_n)
{
    return pe_host->screenshot(mod, path, out, out_n);
}

static PE_MS const char * pe_save_dir(MtMod * mod)
{
    return pe_host->save_dir(mod);
}

static PE_MS const char * pe_data_dir(MtMod * mod)
{
    return pe_host->data_dir(mod);
}

static PE_MS int pe_pad_read(MtMod * mod, int p, MtPad * out)
{
    return pe_host->pad_read(mod, p, out);
}

static PE_MS int pe_pad_hold(MtMod * mod, int p, const MtPad * add)
{
    return pe_host->pad_hold(mod, p, add);
}

static PE_MS int pe_key_down(MtMod * mod, const char * key)
{
    return pe_host->key_down(mod, key);
}

static PE_MS int pe_color_matrix(MtMod * mod, const float * m12)
{
    return pe_host->color_matrix(mod, m12);
}

static PE_MS int pe_pad_block(MtMod * mod, int p, const MtPad * mask)
{
    return pe_host->pad_block(mod, p, mask);
}

static PE_MS int pe_ui_visible(MtMod * mod, int visible)
{
    return pe_host->ui_visible(mod, visible);
}

static PE_MS int pe_net_request(MtMod * mod, const char * method, const char * url, const char * body, MtNetFn done, void * user)
{
    if (!done)
        return pe_host->net_request(mod, method, url, body, NULL, user);
    return pe_host->net_request(mod, method, url, body, pe_net_tramp, pe_wrap(done, user));
}

static PE_MS int pe_audio_write(MtMod * mod, const int16_t * stereo, int frames)
{
    return pe_host->audio_write(mod, stereo, frames);
}

static PE_MS int pe_audio_queued(MtMod * mod)
{
    return pe_host->audio_queued(mod);
}

static PE_MS int pe_audio_clear(MtMod * mod)
{
    return pe_host->audio_clear(mod);
}

static PE_MS int pe_notify_image(MtMod * mod, const char * text, double seconds, const char * png_path)
{
    return pe_host->notify_image(mod, text, seconds, png_path);
}

static PE_MS uint64_t pe_guest_alloc(MtMod * mod, size_t n)
{
    return pe_host->guest_alloc(mod, n);
}

static PE_MS int pe_request_quit(MtMod * mod, int ask)
{
    return pe_host->request_quit(mod, ask);
}

static PE_MS int pe_config_set(MtMod * mod, const char * key, const char * value)
{
    return pe_host->config_set(mod, key, value);
}

static PE_MS int pe_config_set_choices(MtMod * mod, const char * key, const char *const * names, int n)
{
    return pe_host->config_set_choices(mod, key, names, n);
}

static PE_MS int pe_draw_line(MtMod * mod, float x0, float y0, float x1, float y1, float width, uint32_t rgba)
{
    return pe_host->draw_line(mod, x0, y0, x1, y1, width, rgba);
}

static PE_MS int pe_draw_rect(MtMod * mod, float x, float y, float w, float h, uint32_t rgba)
{
    return pe_host->draw_rect(mod, x, y, w, h, rgba);
}

static PE_MS int pe_draw_text(MtMod * mod, float x, float y, float size, uint32_t rgba, const char * text)
{
    return pe_host->draw_text(mod, x, y, size, rgba, text);
}

static PE_MS int pe_provide(MtMod * mod, const char * name, const void * api)
{
    (void)mod;
    (void)name;
    (void)api;
    return MT_ERR_STATE;
}

static PE_MS const void * pe_find(MtMod * mod, const char * name)
{
    (void)mod;
    (void)name;
    return NULL;
}

static PE_MS int pe_defer(MtMod * mod, void *fn, void * user)
{
    if (!fn)
        return pe_host->defer(mod, NULL, user);
    return pe_host->defer(mod, (void (*)(MtMod *, void *))pe_defer_tramp, pe_wrap(fn, user));
}

static PE_MS uint64_t pe_time_ns(void)
{
    return pe_host->time_ns();
}

static PE_MS int pe_pointer_read(MtMod * mod, MtPointer * out)
{
    return pe_host->pointer_read(mod, out);
}

static PE_MS int pe_ask_text(MtMod * mod, const char * title, const char * initial, int max_bytes, MtAnswerFn done, void * user)
{
    if (!done)
        return pe_host->ask_text(mod, title, initial, max_bytes, NULL, user);
    return pe_host->ask_text(mod, title, initial, max_bytes, pe_answer_tramp, pe_wrap(done, user));
}

static PE_MS int pe_ask_confirm(MtMod * mod, const char * question, MtAnswerFn done, void * user)
{
    if (!done)
        return pe_host->ask_confirm(mod, question, NULL, user);
    return pe_host->ask_confirm(mod, question, pe_answer_tramp, pe_wrap(done, user));
}

static PE_MS int pe_save_identity(MtMod * mod, MtSaveIdentity * out)
{
    return pe_host->save_identity(mod, out);
}

static void pe_fill_host(MtHost *t)
{
    *(void **)&t->log = (void *)pe_log; /* its type is the System V one */
    *(void **)&t->mod_id = (void *)pe_mod_id; /* its type is the System V one */
    *(void **)&t->mod_version = (void *)pe_mod_version; /* its type is the System V one */
    *(void **)&t->mod_dir = (void *)pe_mod_dir; /* its type is the System V one */
    *(void **)&t->hook = (void *)pe_hook; /* its type is the System V one */
    *(void **)&t->reg_get = (void *)pe_reg_get; /* its type is the System V one */
    *(void **)&t->reg_set = (void *)pe_reg_set; /* its type is the System V one */
    *(void **)&t->vreg_get = (void *)pe_vreg_get; /* its type is the System V one */
    *(void **)&t->vreg_set = (void *)pe_vreg_set; /* its type is the System V one */
    *(void **)&t->hook_address = (void *)pe_hook_address; /* its type is the System V one */
    *(void **)&t->hook_kind = (void *)pe_hook_kind; /* its type is the System V one */
    *(void **)&t->call_original = (void *)pe_call_original; /* its type is the System V one */
    *(void **)&t->mem_read = (void *)pe_mem_read; /* its type is the System V one */
    *(void **)&t->mem_write = (void *)pe_mem_write; /* its type is the System V one */
    *(void **)&t->module_base = (void *)pe_module_base; /* its type is the System V one */
    *(void **)&t->resolve = (void *)pe_resolve; /* its type is the System V one */
    *(void **)&t->call_guest = (void *)pe_call_guest; /* its type is the System V one */
    *(void **)&t->subscribe = (void *)pe_subscribe; /* its type is the System V one */
    *(void **)&t->post = (void *)pe_post; /* its type is the System V one */
    *(void **)&t->config_bool = (void *)pe_config_bool; /* its type is the System V one */
    *(void **)&t->config_number = (void *)pe_config_number; /* its type is the System V one */
    *(void **)&t->config_string = (void *)pe_config_string; /* its type is the System V one */
    *(void **)&t->on_config_changed = (void *)pe_on_config_changed; /* its type is the System V one */
    *(void **)&t->frame = (void *)pe_frame; /* its type is the System V one */
    *(void **)&t->notify = (void *)pe_notify; /* its type is the System V one */
    *(void **)&t->screenshot = (void *)pe_screenshot; /* its type is the System V one */
    *(void **)&t->save_dir = (void *)pe_save_dir; /* its type is the System V one */
    *(void **)&t->data_dir = (void *)pe_data_dir; /* its type is the System V one */
    *(void **)&t->pad_read = (void *)pe_pad_read; /* its type is the System V one */
    *(void **)&t->pad_hold = (void *)pe_pad_hold; /* its type is the System V one */
    *(void **)&t->key_down = (void *)pe_key_down; /* its type is the System V one */
    *(void **)&t->color_matrix = (void *)pe_color_matrix; /* its type is the System V one */
    *(void **)&t->pad_block = (void *)pe_pad_block; /* its type is the System V one */
    *(void **)&t->ui_visible = (void *)pe_ui_visible; /* its type is the System V one */
    *(void **)&t->net_request = (void *)pe_net_request; /* its type is the System V one */
    *(void **)&t->audio_write = (void *)pe_audio_write; /* its type is the System V one */
    *(void **)&t->audio_queued = (void *)pe_audio_queued; /* its type is the System V one */
    *(void **)&t->audio_clear = (void *)pe_audio_clear; /* its type is the System V one */
    *(void **)&t->notify_image = (void *)pe_notify_image; /* its type is the System V one */
    *(void **)&t->guest_alloc = (void *)pe_guest_alloc; /* its type is the System V one */
    *(void **)&t->request_quit = (void *)pe_request_quit; /* its type is the System V one */
    *(void **)&t->config_set = (void *)pe_config_set; /* its type is the System V one */
    *(void **)&t->config_set_choices = (void *)pe_config_set_choices; /* its type is the System V one */
    *(void **)&t->draw_line = (void *)pe_draw_line; /* its type is the System V one */
    *(void **)&t->draw_rect = (void *)pe_draw_rect; /* its type is the System V one */
    *(void **)&t->draw_text = (void *)pe_draw_text; /* its type is the System V one */
    *(void **)&t->provide = (void *)pe_provide; /* its type is the System V one */
    *(void **)&t->find = (void *)pe_find; /* its type is the System V one */
    *(void **)&t->defer = (void *)pe_defer; /* its type is the System V one */
    *(void **)&t->time_ns = (void *)pe_time_ns; /* its type is the System V one */
    *(void **)&t->pointer_read = (void *)pe_pointer_read; /* its type is the System V one */
    *(void **)&t->ask_text = (void *)pe_ask_text; /* its type is the System V one */
    *(void **)&t->ask_confirm = (void *)pe_ask_confirm; /* its type is the System V one */
    *(void **)&t->save_identity = (void *)pe_save_identity; /* its type is the System V one */
}
