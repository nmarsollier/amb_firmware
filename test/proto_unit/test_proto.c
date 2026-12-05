/*
 * PROTO01 AMB protocol unit tests — pure CSV framing, parsing, serialization
 * and percent-encoding.  Runs on the host with a plain C compiler (no ESP-IDF,
 * no hardware); the pure sources under main/proto are linked in directly.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "proto_line.h"
#include "proto_csv.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

/* Compound literal field helper: yields a `const proto_csv_field_t *`. */
#define FIELD(s) (&(proto_csv_field_t){ .start = (s), .len = strlen(s) })

/* ── line framing ───────────────────────────────────────────────── */

static char g_valid[8][PROTO_MAX_LINE + 1];
static int g_valid_count;
static char g_invalid[8][PROTO_MAX_LINE + 1];
static int g_invalid_count;

static void collect_line(const char *line, bool valid) {
    if (valid) {
        if (g_valid_count < 8) {
            snprintf(g_valid[g_valid_count], sizeof(g_valid[0]), "%s", line);
            g_valid_count++;
        }
    } else {
        if (g_invalid_count < 8) {
            snprintf(g_invalid[g_invalid_count], sizeof(g_invalid[0]), "%s", line);
            g_invalid_count++;
        }
    }
}

static void reset_lines(void) {
    g_valid_count = 0;
    g_invalid_count = 0;
}

static proto_line_result_t feed(proto_line_parser_t *p, const char *bytes) {
    return proto_line_feed(p, (const uint8_t *) bytes, strlen(bytes), collect_line);
}

static void test_line_basic(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    CHECK(feed(&p, "1,2,3\n") == PROTO_LINE_OK);
    CHECK(g_valid_count == 1 && g_invalid_count == 0);
    CHECK(strcmp(g_valid[0], "1,2,3") == 0);
}

static void test_line_fragmented(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    const char *msg = "11,7,5.5,-33.4,3,0\n";
    for (size_t i = 0; i < strlen(msg); i++) {
        proto_line_feed(&p, (const uint8_t *) &msg[i], 1, collect_line);
    }
    CHECK(g_valid_count == 1 && g_invalid_count == 0);
    CHECK(strcmp(g_valid[0], "11,7,5.5,-33.4,3,0") == 0);
}

static void test_line_multiple_per_read(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    CHECK(feed(&p, "1,2\n3,4\n5,6\n") == PROTO_LINE_OK);
    CHECK(g_valid_count == 3);
    CHECK(strcmp(g_valid[0], "1,2") == 0);
    CHECK(strcmp(g_valid[1], "3,4") == 0);
    CHECK(strcmp(g_valid[2], "5,6") == 0);
}

static void test_line_crlf(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    CHECK(feed(&p, "1,2\r\n") == PROTO_LINE_OK);
    CHECK(g_valid_count == 1 && g_invalid_count == 0);
    CHECK(strcmp(g_valid[0], "1,2") == 0);
}

static void test_line_bad_cr(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    CHECK(feed(&p, "1,2\rx\n3,4\n") == PROTO_LINE_BAD_CR);
    CHECK(g_invalid_count == 1);              /* the "1,2" prefix is delivered */
    CHECK(strcmp(g_invalid[0], "1,2") == 0);
    CHECK(g_valid_count == 1);                /* the following good line */
    CHECK(strcmp(g_valid[0], "3,4") == 0);
}

static void test_line_embedded_nul(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    const uint8_t bytes[] = { '1', ',', '2', '\0', '3', '\n', '4', ',', '5', '\n' };
    CHECK(proto_line_feed(&p, bytes, sizeof(bytes), collect_line)
          == PROTO_LINE_EMBEDDED_NUL);
    CHECK(g_invalid_count == 1);
    CHECK(strcmp(g_invalid[0], "1,2") == 0);
    CHECK(g_valid_count == 1);
    CHECK(strcmp(g_valid[0], "4,5") == 0);
}

static void test_line_oversize(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    char big[PROTO_MAX_LINE + 20];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    CHECK(feed(&p, big) == PROTO_LINE_OVERSIZE);
    CHECK(g_invalid_count == 1);              /* the buffered prefix is delivered */
    CHECK(strlen(g_invalid[0]) == PROTO_MAX_LINE);

    CHECK(feed(&p, "\n1,2\n") == PROTO_LINE_OK);
    CHECK(g_valid_count == 1);
    CHECK(strcmp(g_valid[0], "1,2") == 0);
}

/* An incomplete-line timeout abandons the stuck line: its prefix is delivered
 * as malformed (for correlation), and the continuation is discarded. */
static void test_line_abandon(void) {
    proto_line_parser_t p;
    proto_line_reset(&p);
    reset_lines();

    CHECK(feed(&p, "13,1") == PROTO_LINE_OK);   /* partial line, no LF */
    CHECK(g_valid_count == 0 && g_invalid_count == 0);

    proto_line_abandon(&p, collect_line);       /* idle timeout */
    CHECK(g_invalid_count == 1);                /* the stuck prefix is delivered */
    CHECK(strcmp(g_invalid[0], "13,1") == 0);

    CHECK(feed(&p, "3,1\n") == PROTO_LINE_OK);
    CHECK(g_valid_count == 0);                  /* continuation discarded */
    CHECK(g_invalid_count == 1);                /* no further invalid lines */

    CHECK(feed(&p, "13,7\n") == PROTO_LINE_OK); /* a fresh line parses normally */
    CHECK(g_valid_count == 1);
    CHECK(strcmp(g_valid[0], "13,7") == 0);
}

/* ── field splitting ────────────────────────────────────────────── */

static void test_split(void) {
    proto_csv_field_t f[8];

    CHECK(proto_csv_split("1,2,3", f, 8) == 3);
    CHECK(f[0].len == 1 && f[0].start[0] == '1');
    CHECK(f[2].len == 1 && f[2].start[0] == '3');

    CHECK(proto_csv_split("11,7,5.5,-33.4,3,0", f, 8) == 6);
    CHECK(proto_csv_split("", f, 8) == 1);
    CHECK(f[0].len == 0);
    CHECK(proto_csv_split("1,", f, 8) == 2);   /* trailing comma */
    CHECK(f[1].len == 0);
    CHECK(proto_csv_split(",1", f, 8) == 2);   /* leading comma */
    CHECK(f[0].len == 0);
    CHECK(proto_csv_split("1,,3", f, 8) == 3); /* doubled comma */
    CHECK(f[1].len == 0);
    CHECK(proto_csv_split("1,2", f, 1) == 1);  /* capped at max */
}

/* ── numeric parsing ────────────────────────────────────────────── */

static void test_u32(void) {
    uint32_t v = 0;
    CHECK(proto_csv_field_u32(FIELD("0"), &v) && v == 0);
    CHECK(proto_csv_field_u32(FIELD("4294967295"), &v) && v == 4294967295u);
    CHECK(!proto_csv_field_u32(FIELD("4294967296"), &v)); /* overflow */
    CHECK(!proto_csv_field_u32(FIELD("-1"), &v));         /* sign */
    CHECK(!proto_csv_field_u32(FIELD("+1"), &v));         /* sign */
    CHECK(!proto_csv_field_u32(FIELD("1.5"), &v));        /* fraction */
    CHECK(!proto_csv_field_u32(FIELD("1e3"), &v));        /* exponent */
    CHECK(!proto_csv_field_u32(FIELD("abc"), &v));        /* non-digit */
    CHECK(!proto_csv_field_u32(FIELD(""), &v));           /* empty */
    CHECK(!proto_csv_field_u32(FIELD(" 1"), &v));         /* whitespace */
    CHECK(proto_csv_field_u32(FIELD("007"), &v) && v == 7); /* leading zeros */
}

static void test_u64(void) {
    uint64_t v = 0;
    CHECK(proto_csv_field_u64(FIELD("18446744073709551615"), &v)
          && v == 18446744073709551615ull);
    CHECK(!proto_csv_field_u64(FIELD("18446744073709551616"), &v)); /* overflow */
}

static void test_i64(void) {
    int64_t v = 0;
    CHECK(proto_csv_field_i64(FIELD("0"), &v) && v == 0);
    CHECK(proto_csv_field_i64(FIELD("-9223372036854775808"), &v)
          && v == INT64_MIN);
    CHECK(proto_csv_field_i64(FIELD("9223372036854775807"), &v)
          && v == INT64_MAX);
    CHECK(!proto_csv_field_i64(FIELD("-9223372036854775809"), &v)); /* overflow */
    CHECK(!proto_csv_field_i64(FIELD("+1"), &v));  /* sign */
    CHECK(!proto_csv_field_i64(FIELD("1.5"), &v));  /* fraction */
}

static void test_i32(void) {
    int32_t v = 0;
    CHECK(proto_csv_field_i32(FIELD("-2147483648"), &v) && v == INT32_MIN);
    CHECK(proto_csv_field_i32(FIELD("2147483647"), &v) && v == INT32_MAX);
    CHECK(!proto_csv_field_i32(FIELD("2147483648"), &v));  /* overflow */
    CHECK(!proto_csv_field_i32(FIELD("-2147483649"), &v)); /* overflow */
}

static void test_f32(void) {
    float v = 0.0f;
    CHECK(proto_csv_field_f32(FIELD("0"), &v) && v == 0.0f);
    CHECK(proto_csv_field_f32(FIELD("1.5"), &v) && v == 1.5f);
    CHECK(proto_csv_field_f32(FIELD("-180.000000"), &v) && v == -180.0f);
    CHECK(proto_csv_field_f32(FIELD("00.5"), &v) && v == 0.5f); /* leading zeros */
    CHECK(!proto_csv_field_f32(FIELD("1e3"), &v));  /* exponent */
    CHECK(!proto_csv_field_f32(FIELD("1E3"), &v));  /* exponent */
    CHECK(!proto_csv_field_f32(FIELD("+1.5"), &v)); /* plus */
    CHECK(!proto_csv_field_f32(FIELD(".5"), &v));   /* no int digits */
    CHECK(!proto_csv_field_f32(FIELD("1."), &v));   /* no frac digits */
    CHECK(!proto_csv_field_f32(FIELD("1.5.5"), &v));/* two dots */
    CHECK(!proto_csv_field_f32(FIELD("nan"), &v));  /* non-numeric */
    CHECK(!proto_csv_field_f32(FIELD("inf"), &v));  /* non-numeric */
    CHECK(!proto_csv_field_f32(FIELD(""), &v));     /* empty */
}

/* The 24-byte numeric field maximum (PROTO_CSV_MAX_NUM). */
static proto_csv_field_t num_field(char *buf, int n) {
    for (int i = 0; i < n; i++) {
        buf[i] = '0';
    }
    buf[n] = '\0';
    proto_csv_field_t f = { .start = buf, .len = (size_t) n };
    return f;
}

static void test_numeric_length_limit(void) {
    uint32_t v = 0;
    char b23[24], b24[25], b25[26];
    proto_csv_field_t f23 = num_field(b23, 23);
    proto_csv_field_t f24 = num_field(b24, 24);
    proto_csv_field_t f25 = num_field(b25, 25);

    CHECK(proto_csv_field_u32(&f23, &v) && v == 0);  /* 23 bytes accepted */
    CHECK(proto_csv_field_u32(&f24, &v) && v == 0);  /* 24 bytes accepted (max) */
    CHECK(!proto_csv_field_u32(&f25, &v));           /* 25 bytes rejected */
}

/* ── percent-decoding ───────────────────────────────────────────── */

static void test_decode_text(void) {
    char out[64];

    CHECK(proto_csv_decode_text(FIELD("hello"), out, sizeof(out))
          && strcmp(out, "hello") == 0);
    CHECK(!proto_csv_decode_text(FIELD(""), out, sizeof(out))); /* empty (matches encoder) */
    CHECK(proto_csv_decode_text(FIELD("a%2Cb"), out, sizeof(out))
          && strcmp(out, "a,b") == 0);
    CHECK(proto_csv_decode_text(FIELD("a%25b"), out, sizeof(out))
          && strcmp(out, "a%b") == 0);
    CHECK(!proto_csv_decode_text(FIELD("a%0Ab"), out, sizeof(out))); /* LF control */
    CHECK(!proto_csv_decode_text(FIELD("a%0Db"), out, sizeof(out))); /* CR control */
    CHECK(!proto_csv_decode_text(FIELD("%41"), out, sizeof(out))); /* unlisted */
    CHECK(!proto_csv_decode_text(FIELD("%00"), out, sizeof(out))); /* NUL */
    CHECK(!proto_csv_decode_text(FIELD("%2"), out, sizeof(out)));  /* truncated */
    CHECK(!proto_csv_decode_text(FIELD("%zz"), out, sizeof(out))); /* not hex */
    CHECK(!proto_csv_decode_text(FIELD("abcdef"), out, 4));        /* cap */

    CHECK(!proto_csv_decode_text(FIELD("a\x01b"), out, sizeof(out)));
    CHECK(!proto_csv_decode_text(FIELD("a\x7F"), out, sizeof(out)));

    /* UTF-8: valid sequences pass, invalid ones are rejected. */
    CHECK(proto_csv_decode_text(FIELD("caf\xC3\xA9"), out, sizeof(out)));
    CHECK(!proto_csv_decode_text(FIELD("\xC3"), out, sizeof(out)));    /* truncated */
    CHECK(!proto_csv_decode_text(FIELD("\xC0\x80"), out, sizeof(out)));/* overlong */
    CHECK(!proto_csv_decode_text(FIELD("\xF5\x80\x80\x80"), out, sizeof(out)));
    CHECK(!proto_csv_decode_text(FIELD("\xED\xA0\x80"), out, sizeof(out)));   /* surrogate */
    CHECK(!proto_csv_decode_text(FIELD("\xE0\x80\x80"), out, sizeof(out)));   /* overlong 3-byte */
    CHECK(!proto_csv_decode_text(FIELD("\xF0\x80\x80\x80"), out, sizeof(out))); /* overlong 4-byte */
    CHECK(!proto_csv_decode_text(FIELD("\xF4\x90\x80\x80"), out, sizeof(out))); /* > U+10FFFF */
    CHECK(proto_csv_decode_text(FIELD("\xF0\x90\x80\x80"), out, sizeof(out)));  /* U+10000 */
    CHECK(proto_csv_decode_text(FIELD("\xF4\x8F\xBF\xBF"), out, sizeof(out)));  /* U+10FFFF */
}

/* ── response writer ────────────────────────────────────────────── */

static void test_writer(void) {
    char buf[64];
    proto_csv_writer_t w;

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%u,%lu,%u", 2u, 1ul, 0u);
    proto_csv_put_enum(&w, 0);
    proto_csv_put_enum(&w, 1);
    proto_csv_put_u32(&w, 1234567890u);
    proto_csv_put_i64(&w, -9876543210LL);
    proto_csv_put_f32(&w, -12.5f, 6);
    proto_csv_put_bool(&w, true);
    proto_csv_put_text(&w, "amb", 16);
    CHECK(!w.overflow);
    CHECK(strcmp(buf, "2,1,0,0,1,1234567890,-9876543210,-12.500000,1,amb") == 0);
}

static void test_writer_fixed_precision(void) {
    char buf[64];
    proto_csv_writer_t w;

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_f32(&w, 0.004178074f, 6);
    proto_csv_put_f32(&w, 2.0f, 6);
    proto_csv_put_f32(&w, 300.0f, 4);
    CHECK(!w.overflow);
    CHECK(strcmp(buf, "0.004178,2.000000,300.0000") == 0);
}

static void test_writer_truncation(void) {
    char buf[8];
    proto_csv_writer_t w;

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "1234567890");
    CHECK(w.overflow);
}

/* A non-finite float is a serialization failure (§11), never emitted. */
static void test_put_f32_nonfinite(void) {
    char buf[64];
    proto_csv_writer_t w;

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_f32(&w, NAN, 3);
    CHECK(w.overflow);

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_f32(&w, INFINITY, 3);
    CHECK(w.overflow);
}

/* Outbound percent-encoding of the reserved bytes. */
static void test_put_text_encoding(void) {
    char buf[64];
    proto_csv_writer_t w;

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_text(&w, "a,b%c", 16);
    CHECK(!w.overflow);
    CHECK(strcmp(buf, "a%2Cb%25c") == 0);

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "0,1,0");
    proto_csv_put_text(&w, "x,y", 16);
    CHECK(!w.overflow);
    CHECK(strcmp(buf, "0,1,0,x%2Cy") == 0);

    /* A value longer than its field bound is refused. */
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_text(&w, "toolong", 4);
    CHECK(w.overflow);

    /* A control byte in a text field is refused. */
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_text(&w, "a\x01b", 16);
    CHECK(w.overflow);

    /* Null and empty mandatory text fields are refused. */
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_text(&w, NULL, 16);
    CHECK(w.overflow);

    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_put_text(&w, "", 16);
    CHECK(w.overflow);
}

int main(void) {
    test_line_basic();
    test_line_fragmented();
    test_line_multiple_per_read();
    test_line_crlf();
    test_line_bad_cr();
    test_line_embedded_nul();
    test_line_oversize();
    test_line_abandon();
    test_split();
    test_u32();
    test_u64();
    test_i64();
    test_i32();
    test_f32();
    test_numeric_length_limit();
    test_decode_text();
    test_writer();
    test_writer_fixed_precision();
    test_writer_truncation();
    test_put_f32_nonfinite();
    test_put_text_encoding();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
