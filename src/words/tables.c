#include "tables.h"

const WordTable word_tables[] = {
    {words_about, &words_about_count},       {words_agents, &words_agents_count},
    {words_cards, &words_cards_count},       {words_comfort, &words_comfort_count},
    {words_commands, &words_commands_count}, {words_devdata, &words_devdata_count},
    {words_engine, &words_engine_count},     {words_errors, &words_errors_count},
    {words_export, &words_export_count},     {words_extensions, &words_extensions_count},
    {words_import, &words_import_count},     {words_keep, &words_keep_count},
    {words_keys, &words_keys_count},         {words_links, &words_links_count},
    {words_live, &words_live_count},         {words_logins, &words_logins_count},
    {words_look, &words_look_count},         {words_more, &words_more_count},
    {words_pages, &words_pages_count},       {words_palette, &words_palette_count},
    {words_phones, &words_phones_count},     {words_pick, &words_pick_count},
    {words_proxy, &words_proxy_count},       {words_secrets, &words_secrets_count},
    {words_settings, &words_settings_count}, {words_signins, &words_signins_count},
    {words_sites, &words_sites_count},       {words_spaces, &words_spaces_count},
    {words_sync, &words_sync_count},
    {words_translate, &words_translate_count}, {words_tools, &words_tools_count},
    {words_updates, &words_updates_count},   {words_voice, &words_voice_count},
    {words_welcome, &words_welcome_count},   {words_window, &words_window_count},
};
const size_t word_table_count = ARRAY_LEN(word_tables);
