/* The multi-draw SPIR-V rewriter over a directory of real engine shader modules (the backend's shader cache).
 * Usage: test_mdi_corpus <input directory> <output directory>. Every module the rewriter accepts is written to the output
 * directory under its own name for spirv-val; the status of each stage is counted. Exit 1 when the rewriter calls a module
 * malformed, 2 on a usage or file error. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../vk_mdi_spirv.h"

enum { EXECUTION_MODEL_VERTEX = 0, EXECUTION_MODEL_FRAGMENT = 4, ENTRY_POINT_OPCODE = 15, HEADER_WORDS = 5, STATUS_COUNT = 6, STAGES = 2,
       VERTEX_CONSTANTS_BINDING = 0, FRAGMENT_CONSTANTS_BINDING = 1, PATH_BYTES = 1024 };
static const char *const status_names[STATUS_COUNT] = { "ok", "no_block", "bad_module", "bad_block", "bad_access", "builtin" };

static uint32_t *read_words(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    *length = 0;
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    const long bytes = ftell(file);
    rewind(file);
    uint32_t *words = bytes > 0 && bytes % 4 == 0 ? malloc((size_t)bytes) : NULL;
    if (words && fread(words, 1, (size_t)bytes, file) != (size_t)bytes) { free(words); words = NULL; }
    fclose(file);
    if (words) *length = (size_t)bytes / 4;
    return words;
}
static int execution_model_of(const uint32_t *words, size_t length)
{
    for (size_t at = HEADER_WORDS; at < length && words[at] >> 16;) {
        if ((words[at] & 0xFFFFu) == ENTRY_POINT_OPCODE) return (int)words[at + 1];
        at += words[at] >> 16;
    }
    return -1;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    DIR *directory = opendir(argv[1]);
    if (!directory) return 2;
    unsigned counts[STAGES][STATUS_COUNT] = { { 0 } }, skipped = 0, written = 0;
    for (struct dirent *entry; (entry = readdir(directory));) {
        const size_t name_length = strlen(entry->d_name);
        if (name_length < 5 || strcmp(entry->d_name + name_length - 4, ".spv")) continue;
        char path[PATH_BYTES];
        snprintf(path, sizeof path, "%s/%s", argv[1], entry->d_name);
        size_t length;
        uint32_t *words = read_words(path, &length);
        const int model = words ? execution_model_of(words, length) : -1;
        if (model != EXECUTION_MODEL_VERTEX && model != EXECUTION_MODEL_FRAGMENT) { ++skipped; free(words); continue; }
        const int fragment = model == EXECUTION_MODEL_FRAGMENT;
        const mdi_spirv_request request = { .is_fragment = fragment,
            .constants_binding = fragment ? FRAGMENT_CONSTANTS_BINDING : VERTEX_CONSTANTS_BINDING,
            .flat_location = mdi_spirv_location_end(words, length, fragment ? MDI_STORAGE_INPUT : MDI_STORAGE_OUTPUT), .carries_slot = 1 };
        uint32_t *out = NULL;
        size_t out_length = 0;
        const mdi_spirv_status status = mdi_rewrite_spirv(words, length, &request, &out, &out_length);
        ++counts[fragment][status];
        if (status == MDI_SPIRV_OK) {
            char out_path[PATH_BYTES];
            snprintf(out_path, sizeof out_path, "%s/%s", argv[2], entry->d_name);
            FILE *file = fopen(out_path, "wb");
            if (!file || fwrite(out, 4, out_length, file) != out_length) return 2;
            fclose(file);
            ++written;
        }
        free(out);
        free(words);
    }
    closedir(directory);
    for (int stage = 0; stage < STAGES; stage++) {
        printf("%s:", stage ? "fragment" : "vertex");
        for (int s = 0; s < STATUS_COUNT; s++) printf(" %s=%u", status_names[s], counts[stage][s]);
        printf("\n");
    }
    printf("skipped=%u written=%u\n", skipped, written);
    return counts[0][MDI_SPIRV_BAD_MODULE] || counts[1][MDI_SPIRV_BAD_MODULE] ? 1 : 0;
}
