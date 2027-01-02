#ifndef WORDS_TABLES_H
#define WORDS_TABLES_H
#include "words.h"

typedef struct WordRow {
    const char* in[LANGUAGES];
} WordRow;

enum { PLURAL_FORMS = 6 };

typedef struct PluralRow {
    const char *one, *other;
    const char* in[LANGUAGES - 1][PLURAL_FORMS];
} PluralRow;

typedef struct WordTable {
    const WordRow* rows;
    const size_t* n;
} WordTable;

extern const WordRow words_about[];
extern const size_t words_about_count;
extern const WordRow words_agents[];
extern const size_t words_agents_count;
extern const WordRow words_cards[];
extern const size_t words_cards_count;
extern const WordRow words_comfort[];
extern const size_t words_comfort_count;
extern const WordRow words_commands[];
extern const size_t words_commands_count;
extern const WordRow words_engine[];
extern const size_t words_engine_count;
extern const WordRow words_errors[];
extern const size_t words_errors_count;
extern const WordRow words_export[];
extern const size_t words_export_count;
extern const WordRow words_extensions[];
extern const size_t words_extensions_count;
extern const WordRow words_import[];
extern const size_t words_import_count;
extern const WordRow words_keep[];
extern const size_t words_keep_count;
extern const WordRow words_keys[];
extern const size_t words_keys_count;
extern const WordRow words_links[];
extern const size_t words_links_count;
extern const WordRow words_live[];
extern const size_t words_live_count;
extern const WordRow words_logins[];
extern const size_t words_logins_count;
extern const WordRow words_look[];
extern const size_t words_look_count;
extern const WordRow words_more[];
extern const size_t words_more_count;
extern const WordRow words_pages[];
extern const size_t words_pages_count;
extern const WordRow words_palette[];
extern const size_t words_palette_count;
extern const WordRow words_phones[];
extern const size_t words_phones_count;
extern const WordRow words_pick[];
extern const size_t words_pick_count;
extern const WordRow words_proxy[];
extern const size_t words_proxy_count;
extern const WordRow words_secrets[];
extern const size_t words_secrets_count;
extern const WordRow words_settings[];
extern const size_t words_settings_count;
extern const WordRow words_signins[];
extern const size_t words_signins_count;
extern const WordRow words_sites[];
extern const size_t words_sites_count;
extern const WordRow words_spaces[];
extern const size_t words_spaces_count;
extern const WordRow words_translate[];
extern const size_t words_translate_count;
extern const WordRow words_sync[];
extern const size_t words_sync_count;
extern const WordRow words_tools[];
extern const size_t words_tools_count;
extern const WordRow words_devdata[];
extern const size_t words_devdata_count;
extern const WordRow words_updates[];
extern const size_t words_updates_count;
extern const WordRow words_voice[];
extern const size_t words_voice_count;
extern const WordRow words_welcome[];
extern const size_t words_welcome_count;
extern const WordRow words_window[];
extern const size_t words_window_count;
extern const WordTable word_tables[];
extern const size_t word_table_count;
extern const PluralRow plural_rows[];
extern const size_t plural_row_count;

#endif
