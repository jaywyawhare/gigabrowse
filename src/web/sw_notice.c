#include "sw_push.h"

WEB_EXPOSE(NotificationEvent)

/**
 * Make the event object for a click on a notification, or for its end.
 * @param w (Web*)
 * @param e (SwEvent*)
 * @return (WebEvent*)
 */
WebEvent* sw_other_event(Web* w, SwEvent* e) {
    if (e->kind == SWE_PUSH)
        return sw_push_event(w, e);
    if (e->kind == SWE_SYNC)
        return sw_sync_event(w, e);
    WebEvent* v =
        web_event_new(w, WI_NotificationEvent,
                      e->kind == SWE_NOTE_CLICK ? S("notificationclick") : S("notificationclose"),
                      (EventInit){0});
    web_event_set(v, "notification", sw_note_object(w, &e->note, e->self.reg));
    web_event_set(v, "action", web_str(w, e->action.p ? e->action : S("")));
    return v;
}
