#include <assert.h>
#include <stdio.h>
#include "arguments.h"

static void records(void) {
    uint8_t bytes[1024] = {0};
    assert(malum_argument_offset(7, 1) == 519);
    assert(malum_argument_offset(7, SIZE_MAX) == SIZE_MAX);
    assert(malum_argument_offset(SIZE_MAX - 100, 1) == SIZE_MAX);
    assert(!malum_argument_slot(NULL, 1024, 0, 0));
    assert(!malum_argument_slot(bytes, sizeof bytes, SIZE_MAX, 0));
    assert(!malum_argument_slot(bytes, sizeof bytes, 0, SIZE_MAX));
    for (size_t base = 0; base < sizeof bytes; ++base) {
        size_t count = (sizeof bytes - base) / 8;
        assert(!malum_argument_slot(bytes, sizeof bytes, base, count));
        for (size_t i = 0; i < count; ++i) {
            uint8_t *field = malum_argument_slot(bytes, sizeof bytes, base, i);
            assert(field == bytes + base + i * 8);
            uint64_t value = 0x1122334455667788ULL + i, copy;
            malum_encode(field, value);
            memcpy(&copy, bytes + base + 8*i, 8);
            assert(copy == value);
        }
    }
}

// Shaders find a texture by the slot alone: no two live textures may share one.
static void tokens(void) {
    static MalumTextureTable table;
    static unsigned objects[65536];
    static uint64_t tokens[MALUM_TEXTURE_SLOTS];
    assert(malum_publish_texture(&table, &objects[2]) == 0x5241565900001002ULL);
    malum_retire_texture(&table, 0x5241565900001002ULL, &objects[2]);
    assert(!malum_find_texture(&table, 0x5241565900001002ULL));
    for (unsigned n = 1; n < MALUM_TEXTURE_SLOTS; ++n) { // every slot but 0, the null texture
        const uint64_t token = malum_publish_texture(&table, &objects[n]);
        const unsigned slot = malum_texture_slot(token);
        assert(token >> 32 == malum_texture_tag >> 32 && slot && !tokens[slot]);
        tokens[slot] = token;
    }
    for (unsigned slot = 1; slot < MALUM_TEXTURE_SLOTS; ++slot) assert(malum_find_texture(&table, tokens[slot]));
    assert(!malum_find_texture(&table, tokens[7] ^ (1ULL << 42)));
    // The one free slot is found among all others in use, and the old number names nothing any more.
    void *gone = malum_find_texture(&table, tokens[700]);
    malum_retire_texture(&table, tokens[700], &objects[60000]); // another object's: stays
    assert(malum_find_texture(&table, tokens[700]) == gone);
    malum_retire_texture(&table, tokens[700], gone);
    const uint64_t again = malum_publish_texture(&table, &objects[50000]);
    assert(malum_texture_slot(again) == 700 && again != tokens[700]);
    assert(malum_find_texture(&table, again) == &objects[50000] && !malum_find_texture(&table, tokens[700]));
    // With none free a texture still gets a number, across the end of the count too.
    table.issued = UINT32_MAX - 2;
    const uint64_t forced = malum_publish_texture(&table, &objects[50001]);
    assert(malum_texture_slot(forced) && malum_find_texture(&table, forced) == &objects[50001]);
}

int main(void) {
    records();
    tokens();
    puts("PASS unaligned argument records, texture identifiers, slot reuse and retirement");
}
