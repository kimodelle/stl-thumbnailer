#!/bin/sh
# SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors
# SPDX-License-Identifier: MIT

# Extracts translatable strings from the plugin sources into a gettext
# template. $XGETTEXT and $podir are provided by KDE's translation scripts.
#
# The strings in src/stlthumbnail.json are deliberately not extracted here:
# KPluginMetaData resolves metadata translations from locale-suffixed JSON
# keys ("Name[de]"), not from gettext catalogs.
$XGETTEXT --from-code=UTF-8 --add-location=file --force-po \
    `find src -name '*.cpp' -o -name '*.h'` \
    -o "$podir/stlthumbnail.pot"
