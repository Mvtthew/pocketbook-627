/* test_image.c: img_dims_ok, img_header_dim, img_check, img_free. */
#include "../src/image.h"
#include "../src/state.h"
#include "testutil.h"

#include <stdlib.h>

static void test_dims(void)
{
    CHECK(!img_dims_ok(0, 10));
    CHECK(!img_dims_ok(10, 0));
    CHECK(!img_dims_ok(-1, 10));
    CHECK(img_dims_ok(1, 1));
    CHECK(img_dims_ok(1024, 1));
    CHECK(img_dims_ok(1, 1024));
    CHECK(!img_dims_ok(1025, 1));
    CHECK(!img_dims_ok(1, 1025));
    CHECK(img_dims_ok(1024, 768));     /* 786432 */
    CHECK(img_dims_ok(768, 1024));
    CHECK(!img_dims_ok(1024, 769));
    CHECK(!img_dims_ok(1024, 1024));
    CHECK(img_dims_ok(734, 864));      /* the PB627 full-page cell */
}

static int hdr(const char *line, const char *name, int *out)
{
    return img_header_dim(line, strlen(line), name, out);
}

static void test_header(void)
{
    int v = -7;
    CHECK(hdr("X-Image-Width: 734\r\n", "X-Image-Width", &v));
    CHECK_INT(v, 734);
    v = -7;
    CHECK(hdr("x-image-height:864", "X-Image-Height", &v));
    CHECK_INT(v, 864);
    CHECK(hdr("X-IMAGE-WIDTH: \t 12 \t\r\n", "x-image-width", &v));
    CHECK_INT(v, 12);
    CHECK(hdr("X-Image-Width: 5\n", "X-Image-Width", &v));
    CHECK_INT(v, 5);

    v = -7;
    CHECK(!hdr("X-Image-Height: 864\r\n", "X-Image-Width", &v));  /* other name */
    CHECK(!hdr("X-Image-Widthx: 864\r\n", "X-Image-Width", &v));  /* longer name */
    CHECK(!hdr("X-Image-Width 864\r\n", "X-Image-Width", &v));    /* no colon */
    CHECK(!hdr("X-Image", "X-Image-Width", &v));
    CHECK(!hdr("HTTP/1.1 200 OK\r\n", "X-Image-Width", &v));
    CHECK_INT(v, -7);   /* untouched when it is not the header */

    /* the header, sent with a bad value: IMG_HDR_BAD, so img_check rejects it */
    static const char *const bad[] = {
        "X-Image-Width: -3\r\n", "X-Image-Width: 0\r\n", "X-Image-Width: 12abc\r\n",
        "X-Image-Width: 1 2\r\n", "X-Image-Width: abc\r\n", "X-Image-Width: \r\n",
        "X-Image-Width:", "X-Image-Width: 99999999999999999999\r\n",
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        v = -7;
        CHECK(hdr(bad[i], "X-Image-Width", &v));
        CHECK_INT(v, IMG_HDR_BAD);
    }
    v = -7;
    CHECK(!img_header_dim(NULL, 0, "X-Image-Width", &v));

    /* n bounds the line: the digits after n are not read */
    const char *line = "X-Image-Width: 734999";
    CHECK(img_header_dim(line, strlen("X-Image-Width: 734"), "X-Image-Width", &v));
    CHECK_INT(v, 734);
}

static void test_check(void)
{
    char err[128];
    CHECK_INT(img_check(734 * 864, 734, 864, 0, 0, err, sizeof err), 0);
    CHECK_STR(err, "");
    CHECK_INT(img_check(734 * 864, 734, 864, 734, 864, err, sizeof err), 0);
    CHECK_STR(err, "");
    CHECK_INT(img_check(734 * 864, 734, 864, 734, 0, err, sizeof err), 0);

    CHECK_INT(img_check(100, 10, 11, 0, 0, err, sizeof err), -1);
    CHECK_STR(err, "image is 100 bytes, expected 110");
    CHECK_INT(img_check(120, 10, 11, 0, 0, err, sizeof err), -1);
    CHECK_STR(err, "image is 120 bytes, expected 110");
    CHECK_INT(img_check(0, 10, 11, 10, 11, err, sizeof err), -1);
    CHECK_STR(err, "image is 0 bytes, expected 110");

    CHECK_INT(img_check(110, 10, 11, 20, 11, err, sizeof err), -1);
    CHECK_STR(err, "image is 20x11, widget wants 10x11");
    CHECK_INT(img_check(110, 10, 11, 0, 12, err, sizeof err), -1);
    CHECK_STR(err, "image is 10x12, widget wants 10x11");

    /* a header sent with an invalid value never passes */
    CHECK_INT(img_check(110, 10, 11, IMG_HDR_BAD, 11, err, sizeof err), -1);
    CHECK_STR(err, "bad X-Image-Width header");
    CHECK_INT(img_check(110, 10, 11, 0, IMG_HDR_BAD, err, sizeof err), -1);
    CHECK_STR(err, "bad X-Image-Height header");

    /* err may be NULL */
    CHECK_INT(img_check(1, 10, 11, 0, 0, NULL, 0), -1);
    /* a short buffer is cut, not overrun */
    char small[8];
    CHECK_INT(img_check(1, 10, 11, 0, 0, small, sizeof small), -1);
    CHECK_INT(strlen(small), 7);
}

static void test_free(void)
{
    img_free(NULL);
    pbm_image *img = calloc(1, sizeof *img);
    CHECK(img != NULL);
    if (!img)
        return;
    img->w = img->h = 4;
    img->px = malloc(16);
    img_free(img);   /* ASan reports a leak if px or img is kept */
}

int main(void)
{
    test_dims();
    test_header();
    test_check();
    test_free();
    return TEST_DONE("test_image");
}
