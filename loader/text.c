/* loader/text.c - the loader's side of the text on screen: the version, the patch counts, the sensors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "text.h"

#include <string.h>

#include "../common/ng_patch.h"
#include "patch.h"

struct ng_text ng_text_block;

void ng_text_begin(const char *version)
{
    memset(&ng_text_block, 0, sizeof ng_text_block);
    ng_text_block.magic = NG_TEXT_MAGIC;
    strncpy(ng_text_block.version, version, sizeof ng_text_block.version - 1);
    for (int i = 0; i < NG_PATCH_MAX; i++) {
        const int r = ng_patch_result(i, NULL);
        ng_text_block.patches_on += r == 1 || r == 2;
        ng_text_block.patches_refused += r == 3;
    }
    for (int i = 0, r; (r = ng_patch_xml_result(i, NULL, NULL)) >= 0; i++) {
        ng_text_block.xml_on += r == 3 || r == 4;
        ng_text_block.xml_refused += r == 5;
    }
    struct ng_sensors none = { -1, -1, -1, -1, -1, -1 };
    ng_text_sensors(&none);
    ng_text_block.stats.seq = 0;
}

void ng_text_sensors(const struct ng_sensors *s)
{
    struct ng_stats *t = (struct ng_stats *)&ng_text_block.stats;
    t->cpu_c = s->cpu_c, t->soc_c = s->soc_c, t->fan_pct = s->fan_pct;
    t->cpu_pct = s->cpu_pct, t->gpu_mhz = s->gpu_mhz, t->power_w = s->power_w;
    t->seq++;
}
