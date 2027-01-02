#include "shell.h"
#include "objc.h"
#include <dlfcn.h>

/**
 * A controller was plugged in or has gone.
 * @param center (CFNotificationCenterRef)
 * @param ud (void*)
 * @param name (CFNotificationName)
 * @param from (const void*)
 * @param info (CFDictionaryRef)
 * @return (void)
 */
static void changed(CFNotificationCenterRef center, void* ud, CFNotificationName name,
                    const void* from, CFDictionaryRef info) {
    pads_changed();
}

/**
 * Load the framework once and listen for controllers.
 * @return (Class) GCController, or Nil without it
 */
static Class controllers(void) {
    static bool asked;
    if (!asked) {
        asked = true;
        dlopen("/System/Library/Frameworks/GameController.framework/GameController",
               RTLD_LAZY | RTLD_LOCAL);
        static const CFStringRef names[] = {CFSTR("GCControllerDidConnectNotification"),
                                            CFSTR("GCControllerDidDisconnectNotification")};
        for (size_t i = 0; i < ARRAY_LEN(names); i++)
            CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), NULL, changed,
                                            names[i], NULL,
                                            CFNotificationSuspensionBehaviorDeliverImmediately);
    }
    return objc_getClass("GCController");
}

/**
 * Read a button; one that this controller does not have is up.
 * @param s (PadState*)
 * @param i (int) its number in the standard layout
 * @param button (id) or nil
 * @return (void)
 */
static void read_button(PadState* s, int i, id button) {
    if (!button)
        return;
    s->button[i] = MSG(f32, button, "value");
    if (MSG(BOOL, button, "isPressed"))
        s->pressed |= 1u << i;
}

/**
 * Read a controller with two sticks.
 * @param g (id) its GCExtendedGamepad
 * @return (PadState)
 */
static PadState read_pad(id g) {
    static const char* const buttons[] = {"buttonA",
                                          "buttonB",
                                          "buttonX",
                                          "buttonY",
                                          "leftShoulder",
                                          "rightShoulder",
                                          "leftTrigger",
                                          "rightTrigger",
                                          "buttonOptions",
                                          "buttonMenu",
                                          "leftThumbstickButton",
                                          "rightThumbstickButton"};
    static const char *const ways[] = {"up", "down", "left", "right"}, *const sticks[] = {
                                                                           "leftThumbstick",
                                                                           "rightThumbstick"};
    PadState s = {0};
    for (int i = 0; i < (int)ARRAY_LEN(buttons); i++)
        read_button(&s, i, MSG(id, g, buttons[i]));
    id cross = MSG(id, g, "dpad");
    for (int i = 0; i < 4; i++)
        read_button(&s, 12 + i, MSG(id, cross, ways[i]));
    read_button(&s, 16, MSG(id, g, "buttonHome"));
    for (int i = 0; i < 2; i++) {
        id stick          = MSG(id, g, sticks[i]);
        s.axis[2 * i]     = MSG(f32, MSG(id, stick, "xAxis"), "value");
        s.axis[2 * i + 1] = -MSG(f32, MSG(id, stick, "yAxis"), "value");
    }
    return s;
}

/**
 * Read all controllers that have the usual layout.
 * @param out (PadState*) PADS of them
 * @return (u32) a bit for each that is there
 */
u32 plat_pads(PadState* out) {
    Class c = controllers();
    if (!c)
        return 0;
    u32 there = 0;
    id all    = MSG(id, (id)c, "controllers");
    long n    = all ? MSG(long, all, "count") : 0;
    for (long i = 0, k = 0; i < n && k < PADS; i++) {
        id g = MSG(id, MSG(id, all, "objectAtIndex:", i), "extendedGamepad");
        if (!g)
            continue;
        out[k]         = read_pad(g);
        out[k].rumbles = MSG(id, MSG(id, all, "objectAtIndex:", i), "haptics") != nil;
        there |= 1u << k++;
    }
    return there;
}

/**
 * Return a constant of Core Haptics or of the controllers.
 * @param name (const char*)
 * @return (id) NSString, or nil
 */
static id named_constant(const char* name) {
    dlopen("/System/Library/Frameworks/CoreHaptics.framework/CoreHaptics", RTLD_LAZY | RTLD_LOCAL);
    const id* at = dlsym(RTLD_DEFAULT, name);
    return at ? *at : nil;
}

/**
 * Make the engine of one handle of a controller and start it.
 * @param haptics (id) GCDeviceHaptics
 * @param where (const char*) the locality
 * @return (id) CHHapticEngine, or nil
 */
static id handle_engine(id haptics, const char* where) {
    id locality = named_constant(where);
    id engine   = locality ? MSG(id, haptics, "createEngineWithLocality:", locality) : nil;
    id error    = nil;
    return engine && MSG(BOOL, engine, "startAndReturnError:", &error) ? MSG(id, engine, "retain")
                                                                       : nil;
}

/**
 * Play a steady shake on an engine.
 * @param engine (id) CHHapticEngine
 * @param strength (f32) 0 to 1
 * @param seconds (double)
 * @return (id) the player, or nil
 */
static id play(id engine, f32 strength, double seconds) {
    id level =
        MSG(id, MSG(id, (id)objc_getClass("CHHapticEventParameter"), "alloc"),
            "initWithParameterID:value:", named_constant("CHHapticEventParameterIDHapticIntensity"),
            strength);
    id event = MSG(id, MSG(id, (id)objc_getClass("CHHapticEvent"), "alloc"),
                   "initWithEventType:parameters:relativeTime:duration:",
                   named_constant("CHHapticEventTypeHapticContinuous"),
                   MSG(id, (id)objc_getClass("NSArray"), "arrayWithObject:", level), 0.0, seconds);
    id error = nil;
    id empty = MSG(id, (id)objc_getClass("NSArray"), "array");
    id pattern =
        MSG(id, MSG(id, (id)objc_getClass("CHHapticPattern"), "alloc"),
            "initWithEvents:parameters:error:",
            MSG(id, (id)objc_getClass("NSArray"), "arrayWithObject:", event), empty, &error);
    id player = pattern ? MSG(id, engine, "createPlayerWithPattern:error:", pattern, &error) : nil;
    if (player)
        MSG(BOOL, player, "startAtTime:error:", 0.0, &error);
    MSG(void, pattern, "release");
    MSG(void, event, "release");
    MSG(void, level, "release");
    return player ? MSG(id, player, "retain") : nil;
}

/**
 * Shake a controller: the slow motor is in the left handle, the fast one in the right.
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32) 0: stop
 * @return (void)
 */
void plat_rumble(int pad, f32 strong, f32 weak, u32 ms) {
    static const char* const where[] = {"GCHapticsLocalityLeftHandle",
                                        "GCHapticsLocalityRightHandle"};

    static struct {
        id controller, engine[2], player[2];
    } kept[PADS];

    Class c      = controllers();
    id all       = c ? MSG(id, (id)c, "controllers") : nil;
    const long n = all ? MSG(long, all, "count") : 0;
    id found     = nil;
    for (long i = 0, k = 0; i < n && !found; i++) {
        id one = MSG(id, all, "objectAtIndex:", i);
        if (MSG(id, one, "extendedGamepad") && k++ == pad)
            found = one;
    }
    id haptics = found && pad >= 0 && pad < PADS ? MSG(id, found, "haptics") : nil;
    if (!haptics)
        return;
    for (int side = 0; side < 2; side++) {
        const f32 strength = side ? weak : strong;
        id error           = nil;
        if (kept[pad].player[side]) {
            MSG(BOOL, kept[pad].player[side], "stopAtTime:error:", 0.0, &error);
            MSG(void, kept[pad].player[side], "release");
            kept[pad].player[side] = nil;
        }
        if (kept[pad].controller != found) {
            MSG(void, kept[pad].engine[side], "release");
            kept[pad].engine[side] = nil;
        }
        if (strength <= 0 || !ms)
            continue;
        if (!kept[pad].engine[side])
            kept[pad].engine[side] = handle_engine(haptics, where[side]);
        if (kept[pad].engine[side])
            kept[pad].player[side] = play(kept[pad].engine[side], strength, ms / 1000.0);
    }
    kept[pad].controller = found;
}
