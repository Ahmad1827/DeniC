// Saving art as PNG and GIF files, without any library. Included by all.c after art.c.

typedef struct { uint8_t *p; size_t n, cap; uint32_t bits; int nbits; } Bytes;
static void put(Bytes *b, uint32_t v) {
    if (b->n == b->cap && !(b->p = realloc(b->p, b->cap = b->cap ? b->cap * 2 : 4096))) dn_fail("out of memory");
    b->p[b->n++] = (uint8_t)v;
}
static void put_all(Bytes *b, const void *p, size_t n) { for (size_t i = 0; i < n; i++) put(b, ((const uint8_t *)p)[i]); }
static void put_bits(Bytes *b, uint32_t v, int n) {   // lowest bit first, as both formats want
    b->bits |= v << b->nbits; b->nbits += n;
    for (; b->nbits >= 8; b->nbits -= 8, b->bits >>= 8) put(b, b->bits);
}
static void flush_bits(Bytes *b) { if (b->nbits) put(b, b->bits); b->bits = 0; b->nbits = 0; }

// ---------- PNG ----------
static void put_be(Bytes *b, uint32_t v) { for (int i = 24; i >= 0; i -= 8) put(b, v >> i); }
static void png_chunk(Bytes *out, const char *kind, const Bytes *data) {
    put_be(out, (uint32_t)data->n);
    size_t from = out->n;
    put_all(out, kind, 4); put_all(out, data->p, data->n);
    uint32_t crc = ~0u;
    for (size_t i = from; i < out->n; i++) { crc ^= out->p[i]; for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0); }
    put_be(out, ~crc);
}
static void huffman(Bytes *b, uint32_t code, int n) { uint32_t r = 0; for (int i = 0; i < n; i++) r |= (code >> i & 1) << (n - 1 - i); put_bits(b, r, n); }
static void deflate_symbol(Bytes *b, int s) {   // the fixed code of the format
    if (s < 144) huffman(b, (uint32_t)(0x30 + s), 8);
    else if (s < 256) huffman(b, (uint32_t)(0x190 + s - 144), 9);
    else if (s < 280) huffman(b, (uint32_t)(s - 256), 7);
    else huffman(b, (uint32_t)(0xC0 + s - 280), 8);
}
static void deflate_copy(Bytes *b, int len, int dist) {   // repeat `len` bytes from `dist` bytes ago
    if (len == 258) deflate_symbol(b, 285);
    else {
        int extra = 0, base = 3, s = 257;
        while (len >= base + (4 << extra) * (extra ? 1 : 2)) { base += (4 << extra) * (extra ? 1 : 2); s += extra ? 4 : 8; extra++; }
        deflate_symbol(b, s + ((len - base) >> extra)); put_bits(b, (uint32_t)((len - base) & ((1 << extra) - 1)), extra);
    }
    int extra = 0, base = 1, s = 0;
    while (dist >= base + (2 << extra) * (extra ? 1 : 2)) { base += (2 << extra) * (extra ? 1 : 2); s += extra ? 2 : 4; extra++; }
    huffman(b, (uint32_t)(s + ((dist - base) >> extra)), 5); put_bits(b, (uint32_t)((dist - base) & ((1 << extra) - 1)), extra);
}
static int same_run(const uint8_t *p, size_t i, size_t n, size_t dist) {
    int k = 0;
    if (dist > i || dist > 32768) return 0;
    while (k < 258 && i + (size_t)k < n && p[i + (size_t)k] == p[i + (size_t)k - dist]) k++;
    return k;
}
static Bytes png_of(const Art *a, int64_t scale) {
    Bytes raw = {0}, z = {0}, head = {0}, out = {0}, none_ = {0};
    int64_t w = a->w * scale, h = a->h * scale;
    size_t row = (size_t)w * 4 + 1;
    for (int64_t y = 0; y < h; y++) {
        put(&raw, 0);
        for (int64_t x = 0; x < w; x++) put_be(&raw, a->px[y / scale * a->w + x / scale].rgba);
    }
    put(&z, 0x78); put(&z, 0x01);
    put_bits(&z, 3, 3);
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < raw.n; i++) { s1 = (s1 + raw.p[i]) % 65521; s2 = (s2 + s1) % 65521; }
    for (size_t i = 0; i < raw.n;) {   // pixel art repeats the pixel before it or the row above
        int left = same_run(raw.p, i, raw.n, 4), up = same_run(raw.p, i, raw.n, row), k = up >= left ? up : left;
        if (k >= 4) { deflate_copy(&z, k, up >= left ? (int)row : 4); i += (size_t)k; }
        else deflate_symbol(&z, raw.p[i++]);
    }
    deflate_symbol(&z, 256);
    flush_bits(&z);
    put_be(&z, s2 << 16 | s1);
    put_be(&head, (uint32_t)w); put_be(&head, (uint32_t)h);
    put_all(&head, "\10\6\0\0\0", 5);   // 8 bits for each of red, green, blue and alpha
    put_all(&out, "\x89PNG\r\n\x1a\n", 8);
    png_chunk(&out, "IHDR", &head); png_chunk(&out, "IDAT", &z); png_chunk(&out, "IEND", &none_);
    free(raw.p); free(z.p); free(head.p);
    return out;
}

// ---------- GIF ----------
static void put_le(Bytes *b, uint32_t v) { put(b, v); put(b, v >> 8); }
static uint32_t coarse(uint32_t rgba, int bits) {   // fewer shades, when a frame has more colors than a GIF can hold
    uint32_t r = 0;
    for (int i = 24; i > 0; i -= 8) { uint32_t top = (1u << bits) - 1, v = ((rgba >> i & 255) * top + 127) / 255; r |= (v * 255 / top) << i; }
    return r | 255;
}
// Numbers the colors of a frame: 0 is transparent. Gives the size of the table, always a power of two.
static int gif_table(const Art *a, uint8_t *dots, uint32_t table[256]) {
    for (int bits = 8;; bits--) {
        int n = 1, last = 1;
        int64_t i = 0;
        for (; i < a->w * a->h; i++) {
            uint32_t c = a->px[i].rgba;
            if ((c & 255) < 128) { dots[i] = 0; continue; }
            c = coarse(c, bits);
            if (last >= n || table[last] != c) for (last = 1; last < n && table[last] != c; last++) ;
            if (last == n) { if (n == 256) break; table[n++] = c; }
            dots[i] = (uint8_t)last;
        }
        if (i < a->w * a->h) continue;
        int size = 4;
        while (size < n) size *= 2;
        for (table[0] = 0; n < size; n++) table[n] = 0;
        return size;
    }
}
static void gif_pixels(Bytes *out, const Art *a, const uint8_t *dots, int64_t scale, int table_bits) {    // LZW
    Bytes b = {0};
    int clear = 1 << table_bits, next = clear + 2, size = table_bits + 1;
    uint16_t (*tree)[256] = calloc(4096, sizeof *tree);     // tree[a][c]: the code for what a means, followed by c
    if (!tree) dn_fail("out of memory");
    put_bits(&b, (uint32_t)clear, size);
    int now = -1;
    for (int64_t y = 0; y < a->h * scale; y++) for (int64_t x = 0; x < a->w * scale; x++) {
        int c = dots[y / scale * a->w + x / scale];
        if (now < 0) { now = c; continue; }
        if (tree[now][c]) { now = tree[now][c]; continue; }
        put_bits(&b, (uint32_t)now, size);
        if (next < 4096) {
            if (next == 1 << size) size++;
            tree[now][c] = (uint16_t)next++;
        } else {     // full: start over
            put_bits(&b, (uint32_t)clear, size);
            memset(tree, 0, 4096 * sizeof *tree);
            next = clear + 2; size = table_bits + 1;
        }
        now = c;
    }
    put_bits(&b, (uint32_t)now, size);
    if (next == 1 << size && size < 12) size++;     // the reader has added one more code by now
    put_bits(&b, (uint32_t)clear + 1, size);
    flush_bits(&b);
    put(out, (uint32_t)table_bits);
    for (size_t i = 0; i < b.n; i += 255) { size_t k = b.n - i < 255 ? b.n - i : 255; put(out, (uint32_t)k); put_all(out, b.p + i, k); }
    put(out, 0);
    free(b.p); free(tree);
}
static Bytes gif_of(Art *const *a, int64_t n, int64_t scale, double fps) {
    Bytes out = {0};
    int64_t w = a[0]->w, h = a[0]->h;
    uint8_t *dots = malloc((size_t)(w * h));
    if (!dots) dn_fail("out of memory");
    put_all(&out, "GIF89a", 6);
    put_le(&out, (uint32_t)(w * scale)); put_le(&out, (uint32_t)(h * scale));
    put_all(&out, "\0\0\0", 3);
    if (n > 1) put_all(&out, "\x21\xFF\x0BNETSCAPE2.0\3\1\0\0\0", 19);      // repeat forever
    for (int64_t i = 0; i < n; i++) {
        uint32_t table[256];
        int size = gif_table(a[i], dots, table), bits = 2;
        while (1 << bits < size) bits++;
        long wait = lround((double)(i + 1) * 100 / fps) - lround((double)i * 100 / fps);     // hundredths of a second
        put_all(&out, "\x21\xF9\4\x09", 4); put_le(&out, (uint32_t)(wait < 2 ? 2 : wait > 65535 ? 65535 : wait)); put_all(&out, "\0\0", 2);
        put(&out, 0x2C); put_le(&out, 0); put_le(&out, 0); put_le(&out, (uint32_t)(w * scale)); put_le(&out, (uint32_t)(h * scale));
        put(&out, 0x80u | (uint32_t)(bits - 1));
        for (int k = 0; k < size; k++) { put(&out, table[k] >> 24); put(&out, table[k] >> 16); put(&out, table[k] >> 8); }
        gif_pixels(&out, a[i], dots, scale, bits);
    }
    put(&out, 0x3B);
    free(dots);
    return out;
}

// ---------- files ----------
static bool ends_in(const char *path, const char *with) {
    size_t n = strlen(path), k = strlen(with);
    return n > k && !strcasecmp(path + n - k, with);
}
void dn_art_save(Art *const *a, int64_t n, const char *path, int64_t scale, double fps) {   // one art, or the frames of an animation
    bool gif = ends_in(path, ".gif");
    if (!n) dn_fail("there are no frames to save in %s", path);
    if (!gif && !ends_in(path, ".png")) dn_fail("art is saved as .png or .gif, not as %s", path);
    if (!gif && n > 1) dn_fail("a .png holds one picture, not %ld; save the frames as .gif", n);
    if (!(fps > 0)) dn_fail("an animation needs more than %g frames per second", fps);
    for (int64_t i = 0; i < n; i++) {
        if (!a[i]->w || !a[i]->h) dn_fail("this art is empty: there is nothing to save in %s", path);
        if (a[i]->w != a[0]->w || a[i]->h != a[0]->h) dn_fail("frame %ld is %ld by %ld pixels, but the first one is %ld by %ld", i + 1, a[i]->w, a[i]->h, a[0]->w, a[0]->h);
    }
    if (scale < 1 || scale > 1 << 14 || a[0]->w * scale > 1 << 14 || a[0]->h * scale > 1 << 14) dn_fail("can't save %ld by %ld pixels %ld times as large", a[0]->w, a[0]->h, scale);
    Bytes b = gif ? gif_of(a, n, scale, fps) : png_of(a[0], scale);
    FILE *f = fopen(path, "wb");
    if (!f) dn_fail("can't write %s: %s", path, strerror(errno));
    size_t k = fwrite(b.p, 1, b.n, f);
    if (fclose(f) || k != b.n) dn_fail("can't write %s: %s", path, strerror(errno));
    free(b.p);
}
