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
static bool ends_in(const char *path, const char *with) {
    size_t n = strlen(path), k = strlen(with);
    return n > k && !strcasecmp(path + n - k, with);
}
void dn_art_save(const Art *a, const char *path, int64_t scale) {
    if (scale < 1 || (a->w && a->h && (scale > (1 << 14) || a->w * scale > (1 << 14) || a->h * scale > (1 << 14)))) dn_fail("can't save an art of %ld by %ld pixels %ld times as large", a->w, a->h, scale);
    if (!a->w || !a->h) dn_fail("this art is empty: there is nothing to save in %s", path);
    if (!ends_in(path, ".png")) dn_fail("art is saved as .png, not as %s", path);
    Bytes b = png_of(a, scale);
    FILE *f = fopen(path, "wb");
    if (!f) dn_fail("can't write %s: %s", path, strerror(errno));
    size_t n = fwrite(b.p, 1, b.n, f);
    if (fclose(f) || n != b.n) dn_fail("can't write %s: %s", path, strerror(errno));
    free(b.p);
}
