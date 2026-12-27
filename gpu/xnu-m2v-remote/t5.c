// SPDX-License-Identifier: GPL-2.0-or-later
// t5: a client that sends what is not the protocol (proto.h). server.c's serve() takes the messages from a socket pair;
// the bridge is stood in for (gen_stub.c: every function does nothing) but for the functions below, which stop the
// process when they are handed an object of another type. A buffer's contents here are a page with no memory before it.
// (build.sh check)
#define main xm2v_server_main
#include "server.c"
#undef main
#include <sys/mman.h>

struct fake { int kind; uint8_t *mem; uint64_t len; };
static void *fake(int kind) { struct fake *f = calloc(1, sizeof *f); f->kind = kind; return f; }
static void *is(const void *p, int kind, const char *fn) {
    if (((const struct fake *)p)->kind != kind) { fprintf(stderr, "t5: %s was handed an object of another type\n", fn); abort(); }
    return (void *)p;
}
const char *xm2v_last_error(void) { return "the stand-in"; }
Xm2vDevice *xm2v_device_open(const char *l, const char *i, const char *c) { (void)l; (void)i; (void)c; return fake(K_Xm2vDevice); }
Xm2vBuffer *xm2v_buffer_new(Xm2vDevice *dev, uint64_t length, uint64_t opts, const void *bytes) {
    (void)opts; (void)bytes; is(dev, K_Xm2vDevice, __func__);
    struct fake *f = fake(K_Xm2vBuffer);
    uint8_t *p = mmap(0, 2 * 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (length > 4096 || p == MAP_FAILED || mprotect(p + 4096, 4096, PROT_READ | PROT_WRITE)) return 0;
    f->mem = p + 4096; f->len = length;
    return (Xm2vBuffer *)f;
}
void *xm2v_buffer_contents(const Xm2vBuffer *buf) { return ((struct fake *)is(buf, K_Xm2vBuffer, __func__))->mem; }
void xm2v_texture_release(Xm2vTexture *tex) { is(tex, K_Xm2vTexture, __func__); }
Xm2vLibrary *xm2v_library_new_with_data(Xm2vDevice *dev, const void *bytes, size_t len) { (void)bytes; (void)len; is(dev, K_Xm2vDevice, __func__); return fake(K_Xm2vLibrary); }
Xm2vFunction *xm2v_library_new_function(Xm2vLibrary *lib, const char *name) { (void)name; is(lib, K_Xm2vLibrary, __func__); return fake(K_Xm2vFunction); }
Xm2vArgumentEncoder *xm2v_function_new_argument_encoder(Xm2vFunction *fn, uint32_t index) { (void)index; is(fn, K_Xm2vFunction, __func__); return fake(K_Xm2vArgumentEncoder); }
uint64_t xm2v_argument_encoder_encoded_length(const Xm2vArgumentEncoder *enc) { is(enc, K_Xm2vArgumentEncoder, __func__); return 64; }
bool xm2v_argument_encoder_set_argument_buffer(Xm2vArgumentEncoder *enc, Xm2vBuffer *buf, uint64_t offset) {	// refuses as the bridge does
    is(enc, K_Xm2vArgumentEncoder, __func__);
    struct fake *b = is(buf, K_Xm2vBuffer, __func__);
    return offset <= b->len && 64 <= b->len - offset;
}
bool xm2v_argument_encoder_set_argument_buffer_array_element(Xm2vArgumentEncoder *enc, Xm2vBuffer *buf, uint64_t start, uint64_t element) {
    (void)start; (void)element; is(enc, K_Xm2vArgumentEncoder, __func__); is(buf, K_Xm2vBuffer, __func__);
    return false;
}

static int to, fails;
static uint64_t next_req = 1;
static void msg(uint32_t op, uint64_t req, const uint64_t *slots, unsigned n, const void *tail, uint64_t tn) {
    struct xr_hdr h = { op, 0, n * 8 + tn, req };
    if (send(to, &h, sizeof h, MSG_NOSIGNAL) != sizeof h || send(to, slots, n * 8, MSG_NOSIGNAL) != n * 8 || send(to, tail, tn, MSG_NOSIGNAL) != (ssize_t)tn) { printf("FAIL  the server is gone\n"); exit(1); }
}
// A message that is answered, and the answer's first word.
static uint64_t ask(uint32_t op, const uint64_t *slots, unsigned n, const void *tail, uint64_t tn) {
    uint64_t req = next_req++, v = 0; struct xr_ans a; uint8_t d[256];
    msg(op, req, slots, n, tail, tn);
    if (recv(to, &a, sizeof a, MSG_WAITALL) != sizeof a || a.req != req || a.len > sizeof d || recv(to, d, a.len, MSG_WAITALL) != (ssize_t)a.len) { printf("FAIL  the server is gone\n"); exit(1); }
    if (a.len >= 8) memcpy(&v, d, 8);
    return v;
}
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

int main(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) { perror("t5: socketpair"); return 2; }
    pid_t pid = fork();
    if (pid < 0) { perror("t5: fork"); return 2; }
    if (!pid) { close(sv[1]); fd = sv[0]; loader = icd = ""; serve(); }
    close(sv[0]); to = sv[1];
    enum { DEV = 1, BUF, NONE, LIB, FN, ENC };
    static const char name[8] = "f";
    check(ask(OP_xm2v_device_open, (uint64_t[]){ DEV, XR_VERSION }, 2, 0, 0) == 1, "a device");
    msg(OP_xm2v_buffer_new, 0, (uint64_t[]){ BUF, DEV, 64, 0, 0, 0 }, 6, 0, 0);
    check(ask(OP_xm2v_library_new_with_data, (uint64_t[]){ LIB, DEV }, 2, name, 8) == 1, "a library");
    check(ask(OP_xm2v_library_new_function, (uint64_t[]){ FN, LIB, 2 }, 3, name, 8) == 1, "a function");
    check(ask(OP_xm2v_function_new_argument_encoder, (uint64_t[]){ ENC, FN, 0 }, 3, 0, 0) == 1, "an argument encoder");
    check(ask(OP_xm2v_argument_encoder_set_argument_buffer, (uint64_t[]){ ENC, BUF, 0, 0 }, 4, 0, 0) == 1, "its argument buffer");

    msg(OP_xm2v_buffer_new, 0, (uint64_t[]){ NONE, BUF, 64, 0, 0, 0 }, 6, 0, 0);
    check(ask(OP_xm2v_library_new_function, (uint64_t[]){ NONE, BUF, 2 }, 3, name, 8) == 0, "a buffer is not a device, nor a library");
    msg(OP_xm2v_texture_release, 0, (uint64_t[]){ BUF }, 1, 0, 0);
    check(ask(OP_xm2v_argument_encoder_set_argument_buffer, (uint64_t[]){ ENC, BUF, 0, 0 }, 4, 0, 0) == 1, "a buffer released as a texture is still the buffer");
    check(ask(OP_xm2v_argument_encoder_set_argument_buffer, (uint64_t[]){ BUF, BUF, 0, 0 }, 4, 0, 0) == 0, "a buffer is not an argument encoder");

    check(ask(OP_xm2v_argument_encoder_set_argument_buffer, (uint64_t[]){ ENC, BUF, ~0ull - 62, 0 }, 4, 0, 0) == 0, "an offset that wraps with the encoded length");
    check(ask(OP_xm2v_argument_encoder_set_argument_buffer_array_element, (uint64_t[]){ ENC, BUF, 1, ~0ull / 64 }, 4, 0, 0) == 0, "an array element that wraps with its start");
    check(ask(OP_xm2v_pixel_format_is_ycbcr, (uint64_t[]){ 0 }, 1, 0, 0) == 0, "the server still answers");
    close(to);
    int st; waitpid(pid, &st, 0);
    check(WIFEXITED(st) && !WEXITSTATUS(st), "and ends when its client is gone");
    return fails != 0;
}
