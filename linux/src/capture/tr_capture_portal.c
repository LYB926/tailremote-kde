#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_portal.h"
#include "tr_displays_kde.h"
#include "portal/tr_portal_session.h"

#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TR_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_MOD_LINEAR 0ULL

struct tr_capture_portal {
    char         display_id[64];
    int          target_fps;
    tr_frame_cb  on_frame;
    tr_cursor_cb on_cursor;
    void        *userdata;

    atomic_bool  stop_req;
    atomic_bool  show_cursor;
    atomic_bool  dmabuf_disabled;
    atomic_bool  settle_pending;

    pthread_t    thread;
    bool         started;

    /* PipeWire loop state (accessed on PW loop thread, guarded by loop lock / stop) */
    pthread_mutex_t loop_mu;
    tr_portal_session_t *portal;
    struct pw_main_loop *pw_loop;
    struct pw_context   *pw_ctx;
    struct pw_core      *pw_core;
    struct pw_stream    *pw_stream;
    struct spa_hook      stream_listener;
    struct spa_source   *settle_timer;

    bool                 format_valid;
    bool                 has_modifier;
    enum spa_video_format spa_fmt;
    uint32_t             drm_fmt;
    uint64_t             modifier;
    uint32_t             width;
    uint32_t             height;

    struct pw_buffer    *held_buf;
    int64_t              last_emit_us;
    uint64_t             frames_emitted;
    atomic_uint_fast64_t next_buf_id;
};

static pthread_once_t g_pw_init_once = PTHREAD_ONCE_INIT;

static void init_pipewire_once(void) {
    pw_init(NULL, NULL);
}

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000LL);
}

static uint32_t spa_to_drm_fourcc(enum spa_video_format fmt) {
    switch (fmt) {
        case SPA_VIDEO_FORMAT_BGRA: return TR_FOURCC('A', 'R', '2', '4');
        case SPA_VIDEO_FORMAT_BGRx: return TR_FOURCC('X', 'R', '2', '4');
        case SPA_VIDEO_FORMAT_RGBA: return TR_FOURCC('A', 'B', '2', '4');
        case SPA_VIDEO_FORMAT_RGBx: return TR_FOURCC('X', 'B', '2', '4');
        default:                    return 0;
    }
}

static void release_held_buffer(tr_capture_portal_t *cap) {
    if (cap->held_buf && cap->pw_stream) {
        pw_stream_queue_buffer(cap->pw_stream, cap->held_buf);
    }
    cap->held_buf = NULL;
}

static unsigned build_enum_formats(tr_capture_portal_t *cap,
                                   struct spa_pod_builder *b,
                                   const struct spa_pod **params) {
    unsigned count = 0;
    int max_fps = cap->target_fps > 0 ? cap->target_fps : 60;
    bool want_dma = !atomic_load(&cap->dmabuf_disabled);

    if (want_dma) {
        struct spa_pod_frame f;
        spa_pod_builder_push_object(b, &f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(b,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(4,
                SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(
                &SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(8192, 8192)),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(
                &SPA_FRACTION((uint32_t)max_fps, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION((uint32_t)max_fps, 1)),
            0);
        /* Linear DMA-BUF matches TailRemote's single-plane VA-API DRM_PRIME_2 importer */
        spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
        spa_pod_builder_long(b, (int64_t)TR_DRM_MOD_LINEAR);
        params[count++] = spa_pod_builder_pop(b, &f);
    }

    /* Always include SHM fallback pod */
    {
        struct spa_pod_frame f;
        spa_pod_builder_push_object(b, &f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(b,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(4,
                SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(
                &SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(8192, 8192)),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(
                &SPA_FRACTION((uint32_t)max_fps, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION((uint32_t)max_fps, 1)),
            0);
        params[count++] = spa_pod_builder_pop(b, &f);
    }

    return count;
}

static void renegotiate_shm_on_loop(tr_capture_portal_t *cap) {
    if (!cap->pw_stream) return;
    release_held_buffer(cap);
    uint8_t storage[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const struct spa_pod *params[3];
    unsigned n = build_enum_formats(cap, &b, params);
    params[n++] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 4, 8),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd)));
    pw_stream_update_params(cap->pw_stream, params, n);
}

static bool emit_pw_buffer(tr_capture_portal_t *cap, struct pw_buffer *pwb, bool is_settle) {
    if (!cap || !pwb || !cap->on_frame || !cap->format_valid) {
        return false;
    }
    struct spa_buffer *spa = pwb->buffer;
    if (!spa || spa->n_datas < 1) {
        return false;
    }
    struct spa_data *d0 = &spa->datas[0];
    if (!d0->chunk) {
        return false;
    }
    struct spa_meta_header *hdr = spa_buffer_find_meta_data(spa, SPA_META_Header, sizeof(*hdr));
    if ((d0->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) ||
        (hdr && (hdr->flags & SPA_META_HEADER_FLAG_CORRUPTED))) {
        return false;
    }
    if (d0->chunk->flags & SPA_CHUNK_FLAG_EMPTY) {
        return false;
    }

    tr_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.width        = cap->width;
    frame.height       = cap->height;
    frame.stride       = (d0->chunk->stride > 0) ? (uint32_t)d0->chunk->stride : (cap->width * 4U);
    frame.drm_format   = cap->drm_fmt;
    frame.drm_modifier = cap->modifier;
    frame.pts_us       = mono_us();
    frame.is_settle    = is_settle;
    frame.y_invert     = false;

    if (d0->type == SPA_DATA_DmaBuf) {
        /* Guardrail: TailRemote's VA-API DRM_PRIME_2 importer expects single-plane linear offset=0 */
        bool compat = (spa->n_datas == 1) &&
                      (cap->modifier == TR_DRM_MOD_LINEAR) &&
                      (d0->fd >= 0) &&
                      ((uint64_t)d0->mapoffset + (uint64_t)d0->chunk->offset == 0ULL);
        struct spa_meta_region *crop = spa_buffer_find_meta_data(spa, SPA_META_VideoCrop, sizeof(*crop));
        if (crop && spa_meta_region_is_valid(crop) &&
            (crop->region.position.x != 0 || crop->region.position.y != 0 ||
             crop->region.size.width != cap->width || crop->region.size.height != cap->height)) {
            compat = false;
        }
#if PW_CHECK_VERSION(1, 2, 0)
        if (spa_buffer_find_meta(spa, SPA_META_SyncTimeline) != NULL) {
            compat = false;
        }
#endif
        if (!compat) {
            fprintf(stderr, "[portal-capture] incompatible DMA-BUF layout (planes=%u mod=0x%" PRIx64 "), switching to SHM\n",
                    spa->n_datas, cap->modifier);
            atomic_store(&cap->dmabuf_disabled, true);
            renegotiate_shm_on_loop(cap);
            return false;
        }

        frame.is_dmabuf = true;
        frame.dmabuf_fd = (int)d0->fd;
        frame.dmabuf_id = (uint64_t)(uintptr_t)pwb->user_data;
    } else if ((d0->type == SPA_DATA_MemFd || d0->type == SPA_DATA_MemPtr) && d0->data) {
        if (d0->chunk->offset > d0->maxsize) {
            return false;
        }
        uint64_t req = (uint64_t)(cap->height - 1U) * (uint64_t)frame.stride + (uint64_t)cap->width * 4ULL;
        if (req > (uint64_t)(d0->maxsize - d0->chunk->offset) || req > (uint64_t)d0->chunk->size) {
            return false;
        }
        frame.is_dmabuf = false;
        frame.dmabuf_fd = -1;
        frame.shm_data  = (const uint8_t *)d0->data + d0->chunk->offset;
        frame.shm_size  = d0->chunk->size;
    } else {
        return false;
    }

    cap->on_frame(&frame, cap->userdata);
    cap->last_emit_us = frame.pts_us;
    if (++cap->frames_emitted == 1) {
        fprintf(stderr, "[portal-capture] first frame delivered (%ux%u %s)\n",
                frame.width, frame.height, frame.is_dmabuf ? "dmabuf" : "shm");
    }
    return true;
}

static void on_pw_state_changed(void *data, enum pw_stream_state old,
                                enum pw_stream_state state, const char *error) {
    (void)old;
    tr_capture_portal_t *cap = (tr_capture_portal_t *)data;
    if (state == PW_STREAM_STATE_ERROR) {
        fprintf(stderr, "[portal-capture] PipeWire stream error: %s\n", error ? error : "unknown");
        if (cap->pw_loop) {
            pw_main_loop_quit(cap->pw_loop);
        }
    }
}

static void on_pw_param_changed(void *data, uint32_t id, const struct spa_pod *param) {
    tr_capture_portal_t *cap = (tr_capture_portal_t *)data;
    if (id != SPA_PARAM_Format) return;

    release_held_buffer(cap);
    if (!param) {
        cap->format_valid = false;
        return;
    }

    struct spa_video_info_raw info;
    memset(&info, 0, sizeof(info));
    if (spa_format_video_raw_parse(param, &info) < 0 ||
        info.size.width == 0 || info.size.height == 0 ||
        info.size.width > 8192 || info.size.height > 8192) {
        cap->format_valid = false;
        return;
    }

    uint32_t drm_fmt = spa_to_drm_fourcc(info.format);
    if (drm_fmt == 0) {
        cap->format_valid = false;
        return;
    }

    bool has_mod = (spa_pod_find_prop(param, NULL, SPA_FORMAT_VIDEO_modifier) != NULL);
    cap->spa_fmt      = info.format;
    cap->drm_fmt      = drm_fmt;
    cap->has_modifier = has_mod;
    cap->modifier     = has_mod ? info.modifier : 0ULL;
    cap->width        = info.size.width;
    cap->height       = info.size.height;
    cap->format_valid = true;

    fprintf(stderr, "[portal-capture] negotiated %ux%u %s mod=0x%" PRIx64 "\n",
            cap->width, cap->height, has_mod ? "DMA-BUF" : "SHM", cap->modifier);

    if (cap->pw_stream) {
        uint8_t storage[256];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
        const struct spa_pod *bparam = spa_pod_builder_add_object(&b,
            SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 4, 8),
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(
                has_mod ? (1 << SPA_DATA_DmaBuf)
                        : ((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
        pw_stream_update_params(cap->pw_stream, &bparam, 1);
    }
}

static void on_pw_add_buffer(void *data, struct pw_buffer *buffer) {
    tr_capture_portal_t *cap = (tr_capture_portal_t *)data;
    uint64_t id = atomic_fetch_add(&cap->next_buf_id, 1ULL) + 1ULL;
    buffer->user_data = (void *)(uintptr_t)id;
}

static void on_pw_remove_buffer(void *data, struct pw_buffer *buffer) {
    tr_capture_portal_t *cap = (tr_capture_portal_t *)data;
    if (cap->held_buf == buffer) {
        cap->held_buf = NULL;
    }
}

static void on_pw_process(void *data) {
    tr_capture_portal_t *cap = (tr_capture_portal_t *)data;
    if (atomic_load(&cap->stop_req)) {
        return;
    }

    struct pw_buffer *b = NULL;
    struct pw_buffer *newest = NULL;
    while ((b = pw_stream_dequeue_buffer(cap->pw_stream)) != NULL) {
        if (newest) {
            pw_stream_queue_buffer(cap->pw_stream, newest);
        }
        newest = b;
    }
    if (!newest) {
        return;
    }

    /* Rate-limit only if compositor pushes faster than target_fps */
    int fps = cap->target_fps > 0 ? cap->target_fps : 60;
    int64_t min_interval_us = (1000000LL / (int64_t)fps) * 85LL / 100LL;
    int64_t now = mono_us();
    bool settle = atomic_exchange(&cap->settle_pending, false);

    if (!settle && cap->last_emit_us > 0 && (now - cap->last_emit_us) < min_interval_us) {
        /* Keep newest as held_buf so settle/next tick has fresh pixels */
        release_held_buffer(cap);
        cap->held_buf = newest;
        return;
    }

    release_held_buffer(cap);
    if (emit_pw_buffer(cap, newest, settle)) {
        /* Retain 1 buffer (out of 4..8 pool) so static desktop settle requests can re-emit */
        cap->held_buf = newest;
    } else {
        pw_stream_queue_buffer(cap->pw_stream, newest);
    }
}

static const struct pw_stream_events k_pw_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_pw_state_changed,
    .param_changed = on_pw_param_changed,
    .add_buffer    = on_pw_add_buffer,
    .remove_buffer = on_pw_remove_buffer,
    .process       = on_pw_process,
};

static int invoke_quit_cb(struct spa_loop *loop, bool async, uint32_t seq,
                          const void *data, size_t size, void *user_data) {
    (void)loop; (void)async; (void)seq; (void)data; (void)size;
    tr_capture_portal_t *cap = (tr_capture_portal_t *)user_data;
    if (cap->pw_loop) {
        pw_main_loop_quit(cap->pw_loop);
    }
    return 0;
}

static int invoke_disable_dmabuf_cb(struct spa_loop *loop, bool async, uint32_t seq,
                                    const void *data, size_t size, void *user_data) {
    (void)loop; (void)async; (void)seq; (void)data; (void)size;
    tr_capture_portal_t *cap = (tr_capture_portal_t *)user_data;
    renegotiate_shm_on_loop(cap);
    return 0;
}

static int invoke_settle_cb(struct spa_loop *loop, bool async, uint32_t seq,
                            const void *data, size_t size, void *user_data) {
    (void)loop; (void)async; (void)seq; (void)data; (void)size;
    tr_capture_portal_t *cap = (tr_capture_portal_t *)user_data;
    if (cap->held_buf && cap->format_valid && !atomic_load(&cap->stop_req)) {
        atomic_store(&cap->settle_pending, false);
        (void)emit_pw_buffer(cap, cap->held_buf, true);
    }
    return 0;
}

static void on_keepalive_timer(void *data, uint64_t expirations) {
    (void)expirations;
    tr_capture_portal_t *cap = (tr_capture_portal_t *)data;
    if (atomic_load(&cap->stop_req)) {
        if (cap->pw_loop) pw_main_loop_quit(cap->pw_loop);
        return;
    }
    if (cap->portal && !tr_portal_session_alive(cap->portal)) {
        fprintf(stderr, "[portal-capture] Portal session closed by compositor\n");
        if (cap->pw_loop) pw_main_loop_quit(cap->pw_loop);
        return;
    }
    if (atomic_exchange(&cap->settle_pending, false) && cap->held_buf && cap->format_valid) {
        (void)emit_pw_buffer(cap, cap->held_buf, true);
    }
}

static void *portal_capture_thread(void *arg) {
    tr_capture_portal_t *cap = (tr_capture_portal_t *)arg;

    bool show_cursor = atomic_load(&cap->show_cursor);
    bool borrowed_virtual = false;
    bool reused_active = false;
    tr_portal_session_t *portal = NULL;
    tr_portal_stream_entry_t selected;
    memset(&selected, 0, sizeof(selected));

    /* 1. If targeting an active Portal VIRTUAL display, attach to its kept-alive session. */
    portal = tr_portal_virtual_acquire(cap->display_id);
    if (portal) {
        borrowed_virtual = true;
        tr_portal_stream_info_t vinfo;
        if (tr_portal_session_info(portal, &vinfo) && vinfo.stream_count > 0) {
            selected = vinfo.streams[0];
        }
    }

    /* 2. Otherwise try reusing an already-open multi-stream physical Portal session
     *    when it unambiguously contains the requested display_id. */
    if (!portal) {
        tr_portal_session_t *active = tr_portal_session_acquire_active();
        if (active && tr_portal_session_alive(active)) {
            tr_portal_stream_info_t ainfo;
            bool exact = false;
            if (tr_portal_session_info(active, &ainfo) &&
                ainfo.cursor_embedded == show_cursor &&
                tr_portal_session_select_stream(active, cap->display_id, &selected, &exact) &&
                exact) {
                portal = active;
                reused_active = true;
            } else {
                tr_portal_session_unref(active);
            }
        } else if (active) {
            tr_portal_session_unref(active);
        }
    }

    /* 3. Open a fresh physical monitor Portal session (request multiple=true when >1 display). */
    if (!portal) {
        tr_display_t displays[16];
        int disp_count = tr_displays_kde_list(displays, 16);
        const char *env_multi = getenv("TAILREMOTE_PORTAL_MULTIPLE");
        bool multiple = (disp_count > 1) || (env_multi && strcmp(env_multi, "1") == 0);

        portal = tr_portal_session_open_ex(TR_PORTAL_SOURCE_MONITOR, true, show_cursor,
                                           multiple, false, 90);
        if (!portal || atomic_load(&cap->stop_req)) {
            if (portal) tr_portal_session_unref(portal);
            return NULL;
        }
        bool exact = false;
        if (!tr_portal_session_select_stream(portal, cap->display_id, &selected, &exact)) {
            tr_portal_session_unref(portal);
            return NULL;
        }
        if (cap->display_id[0] && !exact) {
            fprintf(stderr,
                    "[portal-capture] requested display '%s' did not match any portal stream; using node=%u\n",
                    cap->display_id, selected.node_id);
        }
    }

    if (atomic_load(&cap->stop_req) || selected.node_id == 0) {
        tr_portal_session_unref(portal);
        return NULL;
    }

    int pw_fd = (borrowed_virtual || reused_active)
                    ? tr_portal_session_open_pw_fd(portal)
                    : tr_portal_session_take_pw_fd(portal);
    if (pw_fd < 0) {
        tr_portal_session_unref(portal);
        return NULL;
    }

    pthread_once(&g_pw_init_once, init_pipewire_once);

    struct pw_main_loop *pw_loop = pw_main_loop_new(NULL);
    if (!pw_loop) {
        close(pw_fd);
        tr_portal_session_unref(portal);
        return NULL;
    }

    struct pw_context *pw_ctx = pw_context_new(pw_main_loop_get_loop(pw_loop), NULL, 0);
    if (!pw_ctx) {
        close(pw_fd);
        pw_main_loop_destroy(pw_loop);
        tr_portal_session_unref(portal);
        return NULL;
    }

    /* pw_context_connect_fd takes ownership of pw_fd */
    struct pw_core *pw_core = pw_context_connect_fd(pw_ctx, pw_fd, NULL, 0);
    if (!pw_core) {
        pw_context_destroy(pw_ctx);
        pw_main_loop_destroy(pw_loop);
        tr_portal_session_unref(portal);
        return NULL;
    }

    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        NULL);
    struct pw_stream *pw_stream = pw_stream_new(pw_core, "tailremote-portal-capture", props);
    if (!pw_stream) {
        pw_core_disconnect(pw_core);
        pw_context_destroy(pw_ctx);
        pw_main_loop_destroy(pw_loop);
        tr_portal_session_unref(portal);
        return NULL;
    }

    pthread_mutex_lock(&cap->loop_mu);
    cap->portal    = portal;
    cap->pw_loop   = pw_loop;
    cap->pw_ctx    = pw_ctx;
    cap->pw_core   = pw_core;
    cap->pw_stream = pw_stream;
    pthread_mutex_unlock(&cap->loop_mu);

    if (!borrowed_virtual && !reused_active) {
        tr_portal_session_set_active(portal);
    }

    fprintf(stderr, "[portal-capture] attaching to display='%s' node=%u (%s)\n",
            cap->display_id[0] ? cap->display_id : "(default)",
            selected.node_id,
            borrowed_virtual ? "virtual" : (reused_active ? "shared" : "primary"));

    pw_stream_add_listener(pw_stream, &cap->stream_listener, &k_pw_stream_events, cap);

    uint8_t storage[2048];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const struct spa_pod *params[3];
    unsigned nparams = build_enum_formats(cap, &b, params);

    if (pw_stream_connect(pw_stream, PW_DIRECTION_INPUT, selected.node_id,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS,
                          params, nparams) == 0) {
        cap->settle_timer = pw_loop_add_timer(pw_main_loop_get_loop(pw_loop),
                                              on_keepalive_timer, cap);
        if (cap->settle_timer) {
            struct timespec val = { .tv_sec = 0, .tv_nsec = 250 * 1000000L };
            struct timespec itv = { .tv_sec = 0, .tv_nsec = 250 * 1000000L };
            pw_loop_update_timer(pw_main_loop_get_loop(pw_loop), cap->settle_timer,
                                 &val, &itv, false);
        }

        if (!atomic_load(&cap->stop_req)) {
            pw_main_loop_run(pw_loop);
        }

        if (cap->settle_timer) {
            pw_loop_destroy_source(pw_main_loop_get_loop(pw_loop), cap->settle_timer);
            cap->settle_timer = NULL;
        }
        release_held_buffer(cap);
        pw_stream_disconnect(pw_stream);
    }

    pthread_mutex_lock(&cap->loop_mu);
    cap->pw_stream = NULL;
    cap->pw_core   = NULL;
    cap->pw_ctx    = NULL;
    cap->pw_loop   = NULL;
    cap->portal    = NULL;
    pthread_mutex_unlock(&cap->loop_mu);

    if (!borrowed_virtual && !reused_active) {
        tr_portal_session_clear_active_if(portal);
    }

    pw_stream_destroy(pw_stream);
    pw_core_disconnect(pw_core);
    pw_context_destroy(pw_ctx);
    pw_main_loop_destroy(pw_loop);
    tr_portal_session_unref(portal);
    return NULL;
}

tr_capture_portal_t *tr_capture_portal_create(const char *display_id, int target_fps,
                                              tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                              void *userdata) {
    if (!on_frame) return NULL;
    tr_capture_portal_t *cap = (tr_capture_portal_t *)calloc(1, sizeof(*cap));
    if (!cap) return NULL;

    if (display_id && display_id[0]) {
        snprintf(cap->display_id, sizeof(cap->display_id), "%s", display_id);
    }
    cap->target_fps = target_fps > 0 ? target_fps : 60;
    cap->on_frame   = on_frame;
    cap->on_cursor  = on_cursor;
    cap->userdata   = userdata;
    atomic_init(&cap->stop_req, false);
    atomic_init(&cap->show_cursor, true);
    atomic_init(&cap->dmabuf_disabled, false);
    atomic_init(&cap->settle_pending, false);
    atomic_init(&cap->next_buf_id, 1ULL);
    pthread_mutex_init(&cap->loop_mu, NULL);
    return cap;
}

int tr_capture_portal_start(tr_capture_portal_t *cap) {
    if (!cap || cap->started) return -1;
    atomic_store(&cap->stop_req, false);
    if (pthread_create(&cap->thread, NULL, portal_capture_thread, cap) != 0) {
        return -1;
    }
    cap->started = true;
    return 0;
}

void tr_capture_portal_stop(tr_capture_portal_t *cap) {
    if (!cap || !cap->started) return;
    atomic_store(&cap->stop_req, true);

    pthread_mutex_lock(&cap->loop_mu);
    if (cap->pw_loop) {
        pw_loop_invoke(pw_main_loop_get_loop(cap->pw_loop),
                       invoke_quit_cb, 0, NULL, 0, false, cap);
    }
    pthread_mutex_unlock(&cap->loop_mu);

    pthread_join(cap->thread, NULL);
    cap->started = false;
}

void tr_capture_portal_set_show_cursor(tr_capture_portal_t *cap, bool show) {
    if (!cap) return;
    atomic_store(&cap->show_cursor, show);
}

void tr_capture_portal_disable_dmabuf(tr_capture_portal_t *cap) {
    if (!cap) return;
    if (!atomic_exchange(&cap->dmabuf_disabled, true)) {
        pthread_mutex_lock(&cap->loop_mu);
        if (cap->pw_loop) {
            pw_loop_invoke(pw_main_loop_get_loop(cap->pw_loop),
                           invoke_disable_dmabuf_cb, 0, NULL, 0, false, cap);
        }
        pthread_mutex_unlock(&cap->loop_mu);
    }
}

void tr_capture_portal_request_settle(tr_capture_portal_t *cap) {
    if (!cap) return;
    atomic_store(&cap->settle_pending, true);
    pthread_mutex_lock(&cap->loop_mu);
    if (cap->pw_loop) {
        pw_loop_invoke(pw_main_loop_get_loop(cap->pw_loop),
                       invoke_settle_cb, 0, NULL, 0, false, cap);
    }
    pthread_mutex_unlock(&cap->loop_mu);
}

void tr_capture_portal_destroy(tr_capture_portal_t *cap) {
    if (!cap) return;
    tr_capture_portal_stop(cap);
    pthread_mutex_destroy(&cap->loop_mu);
    free(cap);
}
