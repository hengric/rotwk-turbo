#include "app.h"

int g_lang;

#define X_STR(id, ru, en) {ru, en},
static const WCHAR *const TEXT[][2] = {TEXTS(X_STR)};

const WCHAR *T(int id)
{
    return id >= 0 && id < T_COUNT ? TEXT[id][g_lang] : L"";
}
