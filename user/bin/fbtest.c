#include <tach.h>
#include <tachc.h>

/* fbtest: reads the framebuffer geometry from /proc/fb0 and paints the first
 * pixels of /dev/fb0 with a red/green/blue pattern. */

static unsigned parse_field(const char* text, const char* name) {
    size_t length = strlen(name);
    for (const char* cursor = text; *cursor; cursor++) {
        if (strncmp(cursor, name, length) != 0) continue;
        return (unsigned)atoi(cursor + length);
    }
    return 0;
}

int main(void) {
    int info = open("/proc/fb0", O_RDONLY);
    if (info < 0) {
        puts_fd(2, "fbtest: no framebuffer info\n");
        return 1;
    }
    char text[256];
    ssize_t count = read(info, text, sizeof(text) - 1);
    (void)close(info);
    if (count <= 0) {
        puts_fd(2, "fbtest: cannot read framebuffer info\n");
        return 1;
    }
    text[count] = '\0';
    unsigned width = parse_field(text, "width ");
    unsigned height = parse_field(text, "height ");
    unsigned bpp = parse_field(text, "bpp ");
    if (!width || !height || bpp != 32) {
        printf("fbtest: unsupported framebuffer (%ux%u %ubpp)\n",
               width, height, bpp);
        return 1;
    }
    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0) {
        puts_fd(2, "fbtest: cannot open /dev/fb0\n");
        return 1;
    }
    unsigned colors[3] = {0x00FF0000u, 0x0000FF00u, 0x000000FFu};
    unsigned pixels = width < 96 ? width : 96;
    int written = 0;
    for (int band = 0; band < 3; band++) {
        for (unsigned i = 0; i < pixels; i++) {
            if (write(fb, &colors[band], sizeof(unsigned)) !=
                (ssize_t)sizeof(unsigned))
                break;
            written++;
        }
    }
    (void)close(fb);
    printf("fbtest: %d pixels written (%ux%u %ubpp)\n", written,
           width, height, bpp);
    return written ? 0 : 1;
}
