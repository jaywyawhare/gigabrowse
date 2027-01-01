#ifndef SHELL_KEYDOWN_H
#define SHELL_KEYDOWN_H
#include "shell.h"

enum { VK_ALT_GRAPH = 108 };

typedef struct KeyIn {
    int vk;
    Mods m;
    Str text, plain;
    bool repeat;
} KeyIn;

int keys_from_evdev(int code);
int keys_from_scan(int scan, bool extended);
KeyInfo keys_info(const KeyIn* k);
bool keys_window(Win* w, const KeyIn* k);
void keys_keep(int vk);
bool keys_kept(int vk);
void keys_down(Win* w, const KeyIn* k);
void keys_up(Win* w, const KeyIn* k);
void keys_changed(Win* w, int vk, Mods m, bool down);
const char* keys_label(int cmd);
bool win_alive(const Win* w);
#endif
