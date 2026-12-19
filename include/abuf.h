/** @file
    array buffer (string builder).

    Copyright (C) 2018 Christian Zuckschwerdt

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#ifndef INCLUDE_ABUF_H_
#define INCLUDE_ABUF_H_

#if defined _MSC_VER || defined ESP32 || defined ESP_PLATFORM // Microsoft Visual Studio or ESP32
    // MSC and ESP-IDF have something like C99 restrict as __restrict
    #ifndef restrict
    #define restrict  __restrict
    #endif
#endif
// Defined in newer <sal.h> for MSVC.
#ifndef _Printf_format_string_
#define _Printf_format_string_
#endif

#include <stddef.h>

/// A statically sized string builder.
typedef struct abuf {
    char *head;
    char *tail;
    size_t left;
    int overflow; ///< sticky: set if any write since abuf_init() was truncated for lack of space
} abuf_t;

/// Create a string builder with backing space @p dst of size @p len.
void abuf_init(abuf_t *buf, char *dst, size_t len);

/// Invalidates this string builder.
void abuf_setnull(abuf_t *buf);

/// @return the current tail pointer, usually pointing to the NUL-terminator.
char *abuf_push(abuf_t *buf);

/// Restore a saved tail pointer, adjusts the available space.
void abuf_pop(abuf_t *buf, char *end);

/// Appends the character @p c to the string builder @p buf.
/// Writting a character will NUL-terminate the string builder.
/// @return 1 if the character was written, 0 otherwise.
int abuf_putc(abuf_t *buf, char c);

/// Appends as much as fits and always NUL-terminates.
/// Set the overflow state if the whole string plus its terminating NUL exceed the available length.
/// @return the would-be length (excluding the NUL), like abuf_printf().
int abuf_cat(abuf_t *buf, char const *str);

/// Appends as much as fits and always NUL-terminates.
/// Set the overflow state if the whole string plus its terminating NUL exceed the available length.
/// @return the would-be length (excluding the NUL), like abuf_cat().
int abuf_printf(abuf_t *buf, _Printf_format_string_ char const *restrict format, ...)
#if defined(__GNUC__) || defined(__clang__)
        __attribute__((format(printf, 2, 3)))
#endif
        ;

#endif /* INCLUDE_ABUF_H_ */
