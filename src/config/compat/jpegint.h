/*
 * SPDX-FileCopyrightText: 2026 ZeroTune contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * LVGL's libjpeg-turbo decoder includes <jpegint.h>, libjpeg's internal
 * header, but uses nothing from it. Debian's libjpeg62-turbo-dev doesn't
 * ship that header, so this empty stand-in lets the decoder build.
 */
#pragma once
