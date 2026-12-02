/**
 * \file            semver.c
 * \brief           Bounded SemVer 2.0.0 validation and precedence.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/image.h"

#include <string.h>

typedef struct {
    const char* begin;
    size_t size;
} span_t;

typedef struct {
    span_t core[3];
    span_t prerelease;
} version_t;

static bool digit(char c) {
    return c >= '0' && c <= '9';
}

static bool identifier_char(char c) {
    return digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           c == '-';
}

static bool numeric(span_t text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (!digit(text.begin[i])) {
            return false;
        }
    }
    return true;
}

static bool valid_identifiers(span_t list, bool prerelease) {
    size_t start = 0;
    for (size_t i = 0; i <= list.size; ++i) {
        if (i < list.size && list.begin[i] != '.') {
            if (!identifier_char(list.begin[i])) {
                return false;
            }
            continue;
        }
        span_t part = {list.begin + start, i - start};
        if (!part.size || (prerelease && part.size > 1 &&
                           part.begin[0] == '0' && numeric(part))) {
            return false;
        }
        start = i + 1;
    }
    return true;
}

static bool parse_version(const char* text, version_t* out) {
    if (!text) {
        return false;
    }
    size_t len = 0;
    while (len <= UFF_IMAGE_VERSION_MAX && text[len] != '\0') {
        ++len;
    }
    if (len > UFF_IMAGE_VERSION_MAX) {
        return false;
    }
    size_t i = 0;
    for (size_t field = 0; field < 3; ++field) {
        size_t start = i;
        while (i < len && digit(text[i])) {
            ++i;
        }
        out->core[field] = (span_t){text + start, i - start};
        if (i == start || (i - start > 1 && text[start] == '0')) {
            return false;
        }
        if (field < 2 && (i == len || text[i++] != '.')) {
            return false;
        }
    }
    out->prerelease = (span_t){NULL, 0};
    if (i < len && text[i] == '-') {
        size_t start = ++i;
        while (i < len && text[i] != '+') {
            ++i;
        }
        out->prerelease = (span_t){text + start, i - start};
        if (!valid_identifiers(out->prerelease, true)) {
            return false;
        }
    }
    if (i == len) {
        return true;
    }
    return text[i] == '+' &&
           valid_identifiers((span_t){text + i + 1, len - i - 1}, false);
}

/* Numeric identifiers may exceed machine integer widths. */
static int order_spans(span_t left, span_t right, bool numerically) {
    int by_length = (left.size > right.size) - (left.size < right.size);
    if (numerically && by_length) {
        return by_length;
    }
    size_t common = left.size < right.size ? left.size : right.size;
    int comparison = memcmp(left.begin, right.begin, common);
    return comparison ? (comparison > 0 ? 1 : -1) : by_length;
}

static span_t next_part(span_t* remaining) {
    size_t i = 0;
    while (i < remaining->size && remaining->begin[i] != '.') {
        ++i;
    }
    span_t part = {remaining->begin, i};
    size_t consumed = i + (i < remaining->size ? 1u : 0u);
    remaining->begin += consumed;
    remaining->size -= consumed;
    return part;
}

static int precedence(version_t left, version_t right) {
    for (size_t i = 0; i < 3; ++i) {
        int order = order_spans(left.core[i], right.core[i], true);
        if (order) {
            return order;
        }
    }
    span_t a = left.prerelease, b = right.prerelease;
    if (!a.size || !b.size) {
        return (!a.size) - (!b.size);
    }
    while (a.size && b.size) {
        span_t x = next_part(&a), y = next_part(&b);
        bool nx = numeric(x), ny = numeric(y);
        if (nx != ny) {
            return nx ? -1 : 1;
        }
        int order = order_spans(x, y, nx);
        if (order) {
            return order;
        }
    }
    return (a.size > 0) - (b.size > 0);
}

uff_status_t uff_semver_compare(const char* first, const char* second,
                                int* order) {
    if (!order || !first || !second) {
        return UFF_ERR_ARGUMENT;
    }
    version_t a, b;
    if (!parse_version(first, &a) || !parse_version(second, &b)) {
        return UFF_ERR_FORMAT;
    }
    *order = precedence(a, b);
    return UFF_OK;
}
