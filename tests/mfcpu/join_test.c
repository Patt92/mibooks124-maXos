/* Host test of what WindowServer leaves behind (malum-metal/plugin/cpu/mfcpu_join.c): it goes on after a finished picture, but waits before the picture's
 * textures change, before the next one is left, and before it draws into memory the display has not read yet. The GPU is a counter here. */
#include "mfcpu.h"
#include "mfcpu_render.h"

#include <stdio.h>
#include <stdlib.h>

static int failed;
#define CHECK(x) ((x) ? (void)0 : (printf("line %d: %s\n", __LINE__, #x), (void)++failed))
static uint64_t queued, ended, shown, pictures;

void mfcpu_log(const char *fmt, ...) { (void)fmt; }
uint64_t mfcpu_now_us(void) { return 0; }
bool mfcpu_pass_compared(void) { return false; }
bool mfcpu_pass_gpu(struct mfrp_pass *pass) { (void)pass; return false; }
void mfcpu_pass_drop_draws(struct mfrp_pass *pass) { (void)pass; }
int mfcpu_pass_now(struct mfrp_pass *pass, uint64_t *gpu_us, char *err, size_t err_size) {
    (void)gpu_us, (void)err, (void)err_size;
    ++queued;
    if (!pass->later) ended = queued;
    free(pass);
    return 1;
}
bool mfcpu_gpu_wait(void) { ended = queued; return true; }
bool mfcpu_gpu_wait_to(uint64_t n) {
    if (ended < n) ended = n;
    return true;
}
uint64_t mfcpu_picture_queued(uint32_t number) { pictures = number; return queued; }
void mfcpu_picture_shown(void) { ++shown; }

static void draw(uint32_t into, struct mfrp_ticket *ticket) {
    struct mfrp_pass *p = calloc(1, sizeof(*p));
    if (!p) abort();
    p->d.color[0].handle = into;
    p->d.color[0].pixel_format = 80;
    p->ticket = ticket;
    char err[64];
    CHECK(mfcpu_join_end(p, NULL, err, sizeof(err)) == 1);
}

int main(void) {
    struct mfrp_ticket a = {0}, b = {0};
    draw(5, &a);
    draw(1, &a);
    CHECK(queued == 2 && ended == 0);
    const uint64_t first = mfcpu_join_leave(&a, 1, 7);
    CHECK(first && pictures == 7 && ended == 0 && !a.outstanding);
    CHECK(mfcpu_join_finish(&a) && ended == 0); /* the command buffer has nothing left to wait for */
    draw(2, &b); /* the other of the two pictures */
    CHECK(shown == 0 && queued == 3);
    mfcpu_join_flush_handle(9);
    CHECK(ended == 0);
    mfcpu_join_flush_handle(5); /* drawn by the picture on its way */
    CHECK(ended == 2);
    CHECK(mfcpu_join_left(first) && ended == 2);
    mfcpu_join_flush_handle(2);
    CHECK(ended == 3);

    draw(2, &b);
    const uint64_t second = mfcpu_join_leave(&b, 2, 8);
    draw(1, &a);
    CHECK(ended == 3 && shown == 0);
    const uint64_t third = mfcpu_join_leave(&a, 1, 9); /* one picture at a time */
    CHECK(ended == 4 && third == second + 1);
    CHECK(mfcpu_join_left(second) && ended == 4);
    draw(1, &a); /* the same memory again: the display first, and only once */
    CHECK(shown == 1);
    draw(1, &a);
    CHECK(shown == 1 && ended == 4);
    CHECK(mfcpu_join_left(third) && ended == 5);
    CHECK(mfcpu_join_finish(&a) && ended == queued);
    draw(3, &b);
    (void)mfcpu_join_leave(&b, 3, 10);
    draw(4, NULL); /* a pass that waits, waits for all */
    mfcpu_join_flush();
    CHECK(ended == queued);
    return failed != 0;
}
