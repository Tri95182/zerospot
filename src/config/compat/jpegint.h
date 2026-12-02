/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * LVGL's libjpeg-turbo decoder includes <jpegint.h>, libjpeg's internal
 * header, which Debian's libjpeg62-turbo-dev doesn't ship. The decoder only
 * uses cinfo->marker->read_markers() (to read the EXIF orientation), so this
 * stand-in declares just that struct, with libjpeg-turbo's layout
 * (unchanged since libjpeg 6b).
 */
#pragma once

struct jpeg_marker_reader {
    void (*reset_marker_reader)(j_decompress_ptr cinfo);
    int (*read_markers)(j_decompress_ptr cinfo);
    jpeg_marker_parser_method read_restart_marker;
    boolean saw_SOI;
    boolean saw_SOF;
    int next_restart_num;
    unsigned int discarded_bytes;
};
