/* Modtopia core: shared tag taxonomy (synced with hub/tags.json and mdk/tools/pack.py). MIT. */
#ifndef MT_TAGS_H
#define MT_TAGS_H

#include "modtopia/modtopia_host.h"

typedef struct MtTagDef {
    const char *id;
    int default_scope;
} MtTagDef;

static const MtTagDef MT_TAGS[] = {
    {"gameplay", MT_SCOPE_ALL},
    {"camera", MT_SCOPE_CLIENT},
    {"visual", MT_SCOPE_CLIENT},
    {"texture", MT_SCOPE_CLIENT},
    {"model", MT_SCOPE_CLIENT},
    {"audio", MT_SCOPE_CLIENT},
    {"ui", MT_SCOPE_CLIENT},
    {"hud", MT_SCOPE_CLIENT},
    {"time", MT_SCOPE_ALL},
    {"weather", MT_SCOPE_ALL},
    {"inventory", MT_SCOPE_ALL},
    {"economy", MT_SCOPE_ALL},
    {"map", MT_SCOPE_ALL},
    {"dialogue", MT_SCOPE_CLIENT},
    {"data", MT_SCOPE_ALL},
    {"save", MT_SCOPE_CLIENT},
    {"progress", MT_SCOPE_CLIENT},
    {"net", MT_SCOPE_CLIENT},
    {"integration", MT_SCOPE_CLIENT},
};

#endif
