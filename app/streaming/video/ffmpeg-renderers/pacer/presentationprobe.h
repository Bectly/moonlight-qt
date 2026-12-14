#pragma once

#include <SDL.h>
#include <cstdint>

struct wl_display;
struct wl_surface;
struct wl_event_queue;
struct wl_registry;
struct wl_output;
struct wp_presentation;
struct wp_presentation_feedback;

// Measures how long a rendered frame waits in the Wayland compositor before it reaches the
// screen, using the presentation-time protocol. Moonlight's own statistics end when the frame
// is handed to the compositor, so this is the only way to see compositing and scanout delay.
// All proxies live on a private event queue that is dispatched from the rendering thread.
class PresentationProbe
{
public:
    PresentationProbe();
    ~PresentationProbe();

    bool initialize(SDL_Window* window);

    // Call right before the frame is committed (before the renderer swaps buffers)
    void beforeCommit();

    // Call after rendering: dispatches feedback events and logs the statistics every 10 s
    void poll();

    // Wayland listener callbacks (static C entry points)
    static void registryGlobal(void* data, wl_registry* registry, uint32_t name,
                               const char* interface, uint32_t version);
    static void registryGlobalRemove(void* data, wl_registry* registry, uint32_t name);
    static void clockId(void* data, wp_presentation* presentation, uint32_t clockId);
    static void feedbackSyncOutput(void* data, struct wp_presentation_feedback* feedback, wl_output* output);
    static void feedbackPresented(void* data, struct wp_presentation_feedback* feedback,
                                  uint32_t tvSecHi, uint32_t tvSecLo, uint32_t tvNsec,
                                  uint32_t refresh, uint32_t seqHi, uint32_t seqLo, uint32_t flags);
    static void feedbackDiscarded(void* data, struct wp_presentation_feedback* feedback);

private:
    struct PendingFeedback {
        PresentationProbe* probe;
        uint64_t submitUs;
    };

    void logAndReset();

    wl_display* m_Display;
    wl_surface* m_Surface;
    wl_event_queue* m_Queue;
    wp_presentation* m_Presentation;
    uint32_t m_ClockId;

    uint64_t m_WindowStartUs;
    uint32_t m_Presented;
    uint32_t m_Discarded;
    uint32_t m_ZeroCopy;
    uint64_t m_TotalLatencyUs;
    uint64_t m_MinLatencyUs;
    uint64_t m_MaxLatencyUs;
    uint32_t m_RefreshNs;
};
