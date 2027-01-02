/* air_mesh.h - a mesh function, with the object function before it, as one vertex function.
 *
 * The Adreno 680 has no mesh stage. Where every threadgroup has one thread, as in the functions MoltenVK makes of Vulkan's geometry shaders, a mesh draw
 * is a plain draw: vertex v belongs to corner v % corners of mesh threadgroup v / corners, and the vertex shader runs the object and the mesh function of
 * that threadgroup and keeps the one vertex. Corners of primitives the mesh function did not make lie outside the clip volume. */
#ifndef AIR_MESH_H
#define AIR_MESH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MF_AIR_MESH_NAME "malum.mesh" /* the function in the module made */
#define MF_AIR_MESH_UNUSED 0xff
enum { MF_AIR_MESH_OBJECT = 0, MF_AIR_MESH_MESH = 1 }; /* stages */

struct mf_air_mesh_function {
    const void *bitcode;
    size_t size;
    const char *name;
};

/* Which binding a slot of the vertex function reads: that of slot `slot` of stage `stage`. */
struct mf_air_mesh_slot {
    uint8_t stage, slot; /* stage MF_AIR_MESH_UNUSED: none */
};

struct mf_air_mesh {
    void *bitcode; /* free() */
    size_t size;
    struct mf_air_mesh_slot buffers[31], textures[16], samplers[16];
    uint8_t grid_slot;  /* buffer slot of the draw's uint3 threadgroupsPerGrid */
    uint8_t primitive;  /* MTLPrimitiveType: 0 point, 1 line, 3 triangle */
    uint8_t has_object;
    uint32_t grids;     /* mesh threadgroups of an object threadgroup, at most */
    uint32_t vertices;  /* to draw for each threadgroup of the draw's grid */
};

/* object may be NULL. grids: most mesh threadgroups an object threadgroup starts, where the functions do not say (0: not known). Returns false and the
 * reason where the functions need more than one vertex shader can do. */
int mf_air_mesh_to_vertex(const struct mf_air_mesh_function *object, const struct mf_air_mesh_function *mesh, uint32_t grids, struct mf_air_mesh *out,
                          char *err, size_t err_size);

#ifdef __cplusplus
}
#endif
#endif
