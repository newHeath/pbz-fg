/* ngsc.c - NG shader compiler front end, a PC tool: SPIR-V compute shader -> .ngs (common/ng_shader_file.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   ngsc <in.spv> <out.ngs> [-v]
 *
 * It reads the shader's bindings from the SPIR-V, lays out the resource table, calls the PSBC compiler library
 * (opengnm-psbc with the ps5-opengl PS5 patch; docs/TOOLCHAIN.md) and writes the machine code together with
 * the few numbers a dispatch needs. It refuses what NG's GPU layer does not handle, so a shader that would
 * fail on the console fails here, at build time.
 *
 * NG shader rules (checked here): one descriptor set (0); no arrays of resources; no push constants. A sampled
 * image is a combined image and sampler (a 48-byte entry); a separate sampler or texture is refused.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "psbc_compile.h"

#include "../common/ng_shader_file.h"

#define ADDRESS32_HI 2u /* the upper half of every address a shader reaches through a 32-bit pointer */

__attribute__((noreturn)) static void die(const char *file, const char *what)
{
    fprintf(stderr, "ngsc: %s: %s\n", file, what);
    exit(1);
}

/* --- the bindings, from the SPIR-V --- */

enum { K_NONE, K_STORAGE_IMAGE, K_SAMPLED_IMAGE, K_STRUCT, K_ARRAY };

struct found {
    uint32_t binding;
    uint8_t type;
};

static int reflect(const char *file, const uint32_t *w, size_t n, struct found *out, uint32_t local[3])
{
    if (n < 5 || w[0] != 0x07230203u)
        die(file, "not a SPIR-V file");
    const uint32_t bound = w[3];
    uint8_t *kind = calloc(bound, 1);        /* per type id */
    uint8_t *buffer_block = calloc(bound, 1); /* struct decorated BufferBlock (old style storage buffer) */
    uint32_t *pointee = calloc(bound, 4);    /* per pointer type id */
    uint32_t *binding = malloc(bound * 4), *set = calloc(bound, 4);
    if (!kind || !buffer_block || !pointee || !binding || !set)
        die(file, "no memory");
    memset(binding, 0xff, bound * 4);
    int count = 0, have_local = 0;
    for (int pass = 0; pass < 2; pass++) { /* pass 0: decorations and types; pass 1: variables */
        for (size_t i = 5; i < n;) {
            const uint32_t op = w[i] & 0xffffu, len = w[i] >> 16;
            if (len == 0 || i + len > n)
                die(file, "broken SPIR-V");
            const uint32_t *a = w + i + 1;
            if (pass == 0) {
                if (op == 71 && len >= 3 && a[0] < bound) { /* OpDecorate */
                    if (a[1] == 33 && len >= 4) binding[a[0]] = a[2];
                    if (a[1] == 34 && len >= 4) set[a[0]] = a[2];
                    if (a[1] == 3) buffer_block[a[0]] = 1;
                }
                /* OpTypeImage: id, sampled type, Dim, Depth, Arrayed, MS, Sampled. Sampled 2 is a storage image; any
                 * other image is used through a combined image and sampler (OpTypeSampledImage) only: a separate texture
                 * or sampler is not NG's kind (K_NONE) */
                if (op == 25 && len >= 9 && a[0] < bound)
                    kind[a[0]] = a[6] == 2 ? K_STORAGE_IMAGE : K_NONE;
                if (op == 27 && a[0] < bound) kind[a[0]] = K_SAMPLED_IMAGE;
                if (op == 30 && a[0] < bound) kind[a[0]] = K_STRUCT;
                if ((op == 28 || op == 29) && a[0] < bound) kind[a[0]] = K_ARRAY;
                if (op == 32 && len >= 4 && a[0] < bound) pointee[a[0]] = a[2];
                if (op == 16 && len >= 6 && a[1] == 17) { /* OpExecutionMode LocalSize */
                    local[0] = a[2], local[1] = a[3], local[2] = a[4];
                    have_local = 1;
                }
            } else if (op == 59 && len >= 4) { /* OpVariable */
                const uint32_t type = a[0], id = a[1], cls = a[2];
                if (cls == 9)
                    die(file, "push constants are not used in NG shaders: put the values in the frame block");
                if (cls != 0 && cls != 2 && cls != 12)
                    goto next;
                if (id >= bound || type >= bound || binding[id] == 0xffffffffu)
                    die(file, "a resource has no binding number");
                if (set[id] != 0)
                    die(file, "a resource is not in descriptor set 0");
                if (binding[id] > 127)
                    die(file, "a binding number is above 127");
                const uint32_t target = pointee[type];
                const uint8_t k = target < bound ? kind[target] : K_NONE;
                uint8_t t;
                if (k == K_STORAGE_IMAGE) t = NGS_STORAGE_IMAGE;
                else if (k == K_SAMPLED_IMAGE) t = NGS_SAMPLED_IMAGE;
                else if (k == K_STRUCT) t = cls == 12 || buffer_block[target] ? NGS_STORAGE_BUFFER : NGS_UNIFORM_BUFFER;
                else if (k == K_ARRAY) die(file, "an array of resources: NG shaders use one resource per binding");
                else die(file, "a resource of a kind NG does not use (a texel buffer, or a separate texture or sampler?)");
                if (count == 128)
                    die(file, "too many resources");
                out[count].binding = binding[id];
                out[count].type = t;
                count++;
            }
        next:
            i += len;
        }
    }
    if (!have_local)
        die(file, "no local size: not a compute shader");
    for (int i = 1; i < count; i++) /* sort by binding */
        for (int j = i; j > 0 && out[j].binding < out[j - 1].binding; j--) {
            struct found t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    for (int i = 1; i < count; i++)
        if (out[i].binding == out[i - 1].binding)
            die(file, "two resources share a binding number");
    free(kind), free(buffer_block), free(pointee), free(binding), free(set);
    return count;
}

static uint32_t stride_of(uint8_t type)
{
    return type == NGS_SAMPLED_IMAGE ? 48u : type == NGS_STORAGE_IMAGE ? 32u : 16u;
}

static PsbcDescriptorType psbc_type(uint8_t type)
{
    switch (type) {
    case NGS_UNIFORM_BUFFER: return PSBC_DESCRIPTOR_UNIFORM_BUFFER;
    case NGS_SAMPLED_IMAGE: return PSBC_DESCRIPTOR_COMBINED_IMAGE_SAMPLER;
    case NGS_STORAGE_BUFFER: return PSBC_DESCRIPTOR_STORAGE_BUFFER;
    default: return PSBC_DESCRIPTOR_STORAGE_IMAGE;
    }
}

static bool shader_register(const PsbcShaderMetadata *m, uint32_t index, uint32_t *value)
{
    for (uint32_t i = 0; i < m->shader_register_count; i++)
        if (m->shader_registers[i].offset == index) {
            *value = m->shader_registers[i].value;
            return true;
        }
    return false;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: ngsc <in.spv> <out.ngs> [-v]\n");
        return 2;
    }
    const char *in = argv[1], *outname = argv[2];
    const bool verbose = argc > 3 && !strcmp(argv[3], "-v");

    FILE *f = fopen(in, "rb");
    if (!f)
        die(in, "cannot open");
    fseek(f, 0, SEEK_END);
    const long bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (bytes < 20 || bytes % 4)
        die(in, "not a SPIR-V file");
    uint32_t *spv = malloc((size_t)bytes);
    if (!spv || fread(spv, 1, (size_t)bytes, f) != (size_t)bytes)
        die(in, "cannot read");
    fclose(f);

    static struct found found[128];
    uint32_t local[3];
    const int count = reflect(in, spv, (size_t)bytes / 4, found, local);

    static PsbcCompileOptions opts; /* zero: every option NG does not use is off */
    opts.target = PSBC_TARGET_PS5;
    opts.stage = PSBC_STAGE_COMPUTE;
    opts.entrypoint = "main";
    opts.optimise = true;
    opts.address32_hi = ADDRESS32_HI;
    static struct ngs_binding table[128];
    uint32_t offset = 0;
    for (int i = 0; i < count; i++) {
        table[i].binding = (uint8_t)found[i].binding;
        table[i].type = found[i].type;
        table[i].stride = (uint16_t)stride_of(found[i].type);
        table[i].offset = offset;
        opts.descriptor_bindings[i] = (PsbcDescriptorBinding){
            .set = 0, .binding = table[i].binding, .type = psbc_type(found[i].type),
            .array_size = 1, .offset = offset, .stride = table[i].stride,
        };
        offset += table[i].stride;
    }
    opts.descriptor_binding_count = (uint32_t)count;

    psbc_init();
    static PsbcShaderOutput result;
    const PsbcResult r = psbc_compile_shader(spv, (size_t)bytes, &opts, &result);
    if (r != PSBC_RESULT_OK)
        die(in, psbc_result_string(r));
    const PsbcShaderMetadata *m = &result.metadata;

    /* what NG's GPU layer does not do, refused here */
    if (m->hardware_stage != PSBC_HW_STAGE_COMPUTE)
        die(in, "the compiler did not make a compute shader");
    if (m->scratch_valid)
        die(in, "the shader needs scratch memory (too many live values): make it simpler");
    if (m->compute_grid_size_valid)
        die(in, "the shader reads gl_NumWorkGroups, which NG does not supply");
    if (m->compute_private_stride)
        die(in, "the shader needs private per-thread memory, which NG does not supply");
    if (m->unresolved_fields & ~(uint32_t)PSBC_UNRESOLVED_PROGRAM_CHECKSUM)
        die(in, "the compiler left a field for a linker NG does not have");
    if (m->compute_workgroup_size[0] != local[0] || m->compute_workgroup_size[1] != local[1] ||
        m->compute_workgroup_size[2] != local[2])
        die(in, "the compiler's workgroup size differs from the shader's local size");
    if (m->address32_hi != ADDRESS32_HI || m->user_sgpr_count > 16)
        die(in, "unexpected compiler metadata");
    if (!result.machine_code || !result.machine_code_size || result.machine_code_size % 4)
        die(in, "no machine code");

    struct ngs_header h;
    memset(&h, 0, sizeof h);
    h.magic = NGS_MAGIC;
    h.code_bytes = (uint32_t)result.machine_code_size;
    h.wave_size = m->compute_wave_size;
    memcpy(h.workgroup, local, sizeof local);
    if (!shader_register(m, 0x212, &h.rsrc1) || !shader_register(m, 0x213, &h.rsrc2) ||
        !shader_register(m, 0x228, &h.rsrc3))
        die(in, "the compiler gave no COMPUTE_PGM_RSRC1/2/3");
    if (h.rsrc2 & 1u) /* COMPUTE_PGM_RSRC2.SCRATCH_EN */
        die(in, "the compiled shader asks for scratch memory");
    /* shared memory (FSR3's passes, core/fsr3.c): the GPU gives a work group what COMPUTE_PGM_RSRC2.LDS_SIZE asks for
     * (bits 15..23, 512-byte units on the PS5's GPU), and NG writes RSRC2 as the compiler gives it. Not yet run on the
     * console by NG (ps5-mvfg's FSR3 ran these shaders with shared memory there through its own driver) */
    if (m->compute_lds_bytes && ((h.rsrc2 >> 15) & 0x1ffu) * 512u < m->compute_lds_bytes)
        die(in, "the shader uses shared memory and the compiler's RSRC2 does not ask for it");
    h.user_words = m->user_sgpr_count;
    h.table_user_word = m->descriptor_set0_valid ? m->descriptor_set0_user_data_dword : NGS_NO_SLOT;
    h.address32_hi = ADDRESS32_HI;

    /* keep only the bindings the compiled shader still has; the table layout stays as it was compiled */
    static struct ngs_binding kept[128];
    uint32_t nkept = 0, table_bytes = 0;
    for (int i = 0; i < count; i++)
        for (uint32_t j = 0; j < m->descriptor_binding_count; j++)
            if (m->descriptor_bindings[j].binding == table[i].binding) {
                if (m->descriptor_bindings[j].offset != table[i].offset ||
                    m->descriptor_bindings[j].stride != table[i].stride)
                    die(in, "the compiler changed the table layout");
                kept[nkept++] = table[i];
                table_bytes = table[i].offset + table[i].stride;
                break;
            }
    if ((nkept != 0) != (h.table_user_word != NGS_NO_SLOT))
        die(in, "bindings and table pointer do not agree");
    h.binding_count = nkept;
    h.table_bytes = table_bytes;
    h.header_bytes = (uint32_t)((sizeof h + nkept * sizeof kept[0] + 15) / 16 * 16);
    uint32_t hash = 0x811c9dc5u;
    for (long i = 0; i < bytes; i++)
        hash = (hash ^ ((const uint8_t *)spv)[i]) * 0x01000193u;
    h.source_hash = hash;

    FILE *o = fopen(outname, "wb");
    if (!o)
        die(outname, "cannot write");
    static const uint8_t pad[16];
    const size_t head = sizeof h + nkept * sizeof kept[0];
    if (fwrite(&h, sizeof h, 1, o) != 1 || (nkept && fwrite(kept, sizeof kept[0], nkept, o) != nkept) ||
        (h.header_bytes > head && fwrite(pad, h.header_bytes - head, 1, o) != 1) ||
        fwrite(result.machine_code, h.code_bytes, 1, o) != 1 || fclose(o) != 0)
        die(outname, "cannot write");

    if (verbose) {
        printf("%s: code %u bytes, wave%u, local %ux%ux%u, rsrc %08x %08x %08x, user words %u, table word %d, "
               "table %u bytes\n",
               outname, h.code_bytes, h.wave_size, local[0], local[1], local[2], h.rsrc1, h.rsrc2, h.rsrc3,
               h.user_words, (int)h.table_user_word, h.table_bytes);
        static const char *names[] = { "?", "uniform buffer", "sampled image", "storage buffer", "storage image",
                                       "sampler", "texture" };
        for (uint32_t i = 0; i < nkept; i++)
            printf("  binding %u: %s at %u\n", kept[i].binding, names[kept[i].type], kept[i].offset);
    }
    psbc_free_output(&result);
    psbc_shutdown();
    return 0;
}
