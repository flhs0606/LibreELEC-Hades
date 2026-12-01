# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 LibreELEC Hades
PAIRS = [
    (
        '        if (r->ll_vivid_tried) {\n'
        '            map_hdrvivid(r, &r->ll_mapping, &image.color, &ll_color, &r->ll_hdrvivid, &vivid_pass, true);\n'
        '            r->ll_vivid_tried = vivid_pass.on;\n'
        '        }',
        '        if (false) {\n'
        '            map_hdrvivid(r, &r->ll_mapping, &image.color, &ll_color, &r->ll_hdrvivid, &vivid_pass, true);\n'
        '            r->ll_vivid_tried = vivid_pass.on;\n'
        '        }',
    ),
]
