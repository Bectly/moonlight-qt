#include "presentationprobe.h"

#include <SDL_syswm.h>
#include <Limelight.h>

#include <wayland-client.h>
#include <time.h>

#include "presentation-time-client-protocol.h"

static const struct wl_registry_listener s_RegistryListener = {
    .global = PresentationProbe::registryGlobal,
    .global_remove = PresentationProbe::registryGlobalRemove,
};

PresentationProbe::PresentationProbe()
    : m_Display(nullptr),
      m_Surface(nullptr),
      m_Queue(nullptr),
      m_Presentation(nullptr),
      m_ClockId(UINT32_MAX),
      m_WindowStartUs(0),
      m_Presented(0),
      m_Discarded(0),
      m_ZeroCopy(0),
      m_TotalLatencyUs(0),
      m_MinLatencyUs(UINT64_MAX),
      m_MaxLatencyUs(0),
      m_RefreshNs(0)
{
}

PresentationProbe::~PresentationProbe()
{
    if (m_Presentation != nullptr) {
        wp_presentation_destroy(m_Presentation);
    }
    if (m_Queue != nullptr) {
        // Pending feedback objects die with the queue's events; their PendingFeedback
        // allocations are freed when the events arrive, so drain whatever is already here.
        wl_display_roundtrip_queue(m_Display, m_Queue);
        wl_event_queue_destroy(m_Queue);
    }
}

bool PresentationProbe::initialize(SDL_Window* window)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);

    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WAYLAND) {
        return false;
    }

    m_Display = info.info.wl.display;
    m_Surface = info.info.wl.surface;
    m_Queue = wl_display_create_queue(m_Display);

    // Bind wp_presentation on our private queue, so SDL's own event loop never runs our
    // listeners and everything here stays on the rendering thread.
    wl_display* displayWrapper = (wl_display*)wl_proxy_create_wrapper(m_Display);
    wl_proxy_set_queue((wl_proxy*)displayWrapper, m_Queue);
    wl_registry* registry = wl_display_get_registry(displayWrapper);
    wl_proxy_wrapper_destroy(displayWrapper);

    wl_registry_add_listener(registry, &s_RegistryListener, this);
    wl_display_roundtrip_queue(m_Display, m_Queue);   // globals
    wl_display_roundtrip_queue(m_Display, m_Queue);   // clock_id
    wl_registry_destroy(registry);

    if (m_Presentation == nullptr) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Presentation: compositor does not offer wp_presentation, no compositor latency statistics");
        return false;
    }

    if (m_ClockId != CLOCK_MONOTONIC) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Presentation: compositor clock %u is not CLOCK_MONOTONIC, no compositor latency statistics",
                    m_ClockId);
        return false;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Presentation: measuring compositor latency");
    return true;
}

static uint64_t monotonicMicroseconds()
{
    // Presentation timestamps use the compositor clock (CLOCK_MONOTONIC, checked in initialize()).
    // LiGetMicroseconds() has its own origin, so it cannot be compared with them.
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

void PresentationProbe::beforeCommit()
{
    auto pending = new PendingFeedback { this, monotonicMicroseconds() };

    static const struct wp_presentation_feedback_listener feedbackListener = {
        .sync_output = PresentationProbe::feedbackSyncOutput,
        .presented = PresentationProbe::feedbackPresented,
        .discarded = PresentationProbe::feedbackDiscarded,
    };

    struct wp_presentation_feedback* feedback = wp_presentation_feedback(m_Presentation, m_Surface);
    wp_presentation_feedback_add_listener(feedback, &feedbackListener, pending);
}

void PresentationProbe::poll()
{
    // SDL's event loop reads the socket; events for our proxies are queued here
    wl_display_dispatch_queue_pending(m_Display, m_Queue);

    uint64_t nowUs = LiGetMicroseconds();
    if (m_WindowStartUs == 0) {
        m_WindowStartUs = nowUs;
    }
    else if (nowUs > m_WindowStartUs + 10000000) {
        logAndReset();
        m_WindowStartUs = nowUs;
    }
}

void PresentationProbe::logAndReset()
{
    if (m_Presented > 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Presentation (last 10 s): %u presented, %u discarded, compositor latency "
                    "min/max/average %.2f/%.2f/%.2f ms, zero-copy %.0f %%, refresh %.2f ms",
                    m_Presented, m_Discarded,
                    m_MinLatencyUs / 1000.0, m_MaxLatencyUs / 1000.0,
                    (double)m_TotalLatencyUs / m_Presented / 1000.0,
                    100.0 * m_ZeroCopy / m_Presented,
                    m_RefreshNs / 1000000.0);
    }
    else if (m_Discarded > 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Presentation (last 10 s): 0 presented, %u discarded", m_Discarded);
    }

    m_Presented = m_Discarded = m_ZeroCopy = 0;
    m_TotalLatencyUs = m_MaxLatencyUs = 0;
    m_MinLatencyUs = UINT64_MAX;
}

void PresentationProbe::registryGlobal(void* data, wl_registry* registry, uint32_t name,
                                       const char* interface, uint32_t)
{
    auto me = (PresentationProbe*)data;

    if (SDL_strcmp(interface, wp_presentation_interface.name) == 0) {
        static const struct wp_presentation_listener presentationListener = {
            .clock_id = PresentationProbe::clockId,
        };

        me->m_Presentation = (wp_presentation*)wl_registry_bind(registry, name, &wp_presentation_interface, 1);
        wp_presentation_add_listener(me->m_Presentation, &presentationListener, me);
    }
}

void PresentationProbe::registryGlobalRemove(void*, wl_registry*, uint32_t)
{
}

void PresentationProbe::clockId(void* data, wp_presentation*, uint32_t clockId)
{
    ((PresentationProbe*)data)->m_ClockId = clockId;
}

void PresentationProbe::feedbackSyncOutput(void*, struct wp_presentation_feedback*, wl_output*)
{
}

void PresentationProbe::feedbackPresented(void* data, struct wp_presentation_feedback* feedback,
                                          uint32_t tvSecHi, uint32_t tvSecLo, uint32_t tvNsec,
                                          uint32_t refresh, uint32_t, uint32_t, uint32_t flags)
{
    auto pending = (PendingFeedback*)data;
    auto me = pending->probe;

    uint64_t presentedUs = ((((uint64_t)tvSecHi << 32) | tvSecLo) * 1000000) + tvNsec / 1000;
    if (presentedUs >= pending->submitUs) {
        uint64_t latencyUs = presentedUs - pending->submitUs;
        me->m_TotalLatencyUs += latencyUs;
        me->m_MinLatencyUs = SDL_min(me->m_MinLatencyUs, latencyUs);
        me->m_MaxLatencyUs = SDL_max(me->m_MaxLatencyUs, latencyUs);
        me->m_Presented++;
        if (flags & WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY) {
            me->m_ZeroCopy++;
        }
        me->m_RefreshNs = refresh;
    }

    wp_presentation_feedback_destroy(feedback);
    delete pending;
}

void PresentationProbe::feedbackDiscarded(void* data, struct wp_presentation_feedback* feedback)
{
    auto pending = (PendingFeedback*)data;
    pending->probe->m_Discarded++;
    wp_presentation_feedback_destroy(feedback);
    delete pending;
}
