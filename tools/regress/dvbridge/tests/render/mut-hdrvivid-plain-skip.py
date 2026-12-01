# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 LibreELEC Hades
PAIRS = [
    (
        '        /* Shared T/UWA 005.1-2024 Ch 9/10 shader for plain PQ HDR Vivid pictures (no HDR10+) */\n'
        '        if (plain && !plain->hlg && !plain->hdr10plus.present && plain->hdrvivid.present &&\n'
        '            !r->plain_vivid_failed) {',
        '        if (false) {',
    ),
]
