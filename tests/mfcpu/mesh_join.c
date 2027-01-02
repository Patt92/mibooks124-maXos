/* Join an object and a mesh function (air_mesh.h), translate the vertex function and say what it reads.
 * usage: mesh_join OBJECT.bc|- NAME MESH.bc NAME [OUT.bc] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air2nir.h"
#include "air_mesh.h"
#include "compiler/nir/nir.h"

static void *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    rewind(f);
    void *p = malloc(*size + 1);
    if (!p || fread(p, 1, *size, f) != *size) exit(2);
    fclose(f);
    return p;
}

static void slots(const char *what, const struct mf_air_mesh_slot *s, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (s[i].stage != MF_AIR_MESH_UNUSED) printf("%s %u: %s %u\n", what, i, s[i].stage ? "mesh" : "object", s[i].slot);
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: %s OBJECT.bc|- NAME MESH.bc NAME [OUT.bc]\n", argv[0]); return 2; }
    struct mf_air_mesh_function object = {0}, mesh = {0};
    if (strcmp(argv[1], "-")) object.bitcode = read_file(argv[1], &object.size), object.name = argv[2];
    mesh.bitcode = read_file(argv[3], &mesh.size), mesh.name = argv[4];
    struct mf_air_mesh joined;
    char err[512];
    if (!mf_air_mesh_to_vertex(object.bitcode ? &object : NULL, &mesh, 0, &joined, err, sizeof(err))) { printf("REFUSED %s\n", err); return 1; }
    if (argc > 5) {
        FILE *f = fopen(argv[5], "wb");
        if (!f || fwrite(joined.bitcode, 1, joined.size, f) != joined.size || fclose(f)) { perror(argv[5]); return 2; }
    }
    glsl_type_singleton_init_or_ref();
    struct mf_air_varyings v = {0};
    struct mf_air_info info;
    nir_shader *s = mf_air_to_nir(NULL, joined.bitcode, joined.size, MF_AIR_MESH_NAME, NULL, &v, &info, err, sizeof(err));
    if (!s) { printf("FAIL %s\n", err); return 1; }
    printf("vertices %u primitive %u grid %u instructions %u blocks %u\n", joined.vertices, joined.primitive, joined.grid_slot, info.instructions, info.blocks);
    slots("buffer", joined.buffers, 31), slots("texture", joined.textures, 16), slots("sampler", joined.samplers, 16);
    for (unsigned i = 0; i < v.count; ++i) printf("varying %s\n", v.names[i]);
    ralloc_free(s);
    free(joined.bitcode);
    return 0;
}
