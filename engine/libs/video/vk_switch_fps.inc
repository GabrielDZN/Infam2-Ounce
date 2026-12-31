/* One display-resolution triangle in the upper left. No guest descriptors or staging allocations. */
#include <hz_build.h>
#include <hz_input_probe.h>
#include <hz_fps_hud.h>
#include <hz_lang.h>
#include <hz_menu.h>
#include <hz_perf.h>

enum { HUD_CELL_WIDTH = 12, HUD_CELL_HEIGHT = 18, HUD_COLUMNS = 36 };
static const char hud_alphabet[] = " 0123456789.hz-BASEOTLFPgfast";
static const VkRect2D hud_rect = {{0,0}, {HUD_COLUMNS * HUD_CELL_WIDTH, HUD_CELL_HEIGHT}};
static const char hud_fragment[] =
    "#version 450\n"
    "layout(push_constant) uniform Text { uint letters[9]; } text;"
    "layout(location=0) out vec4 color;"
    // Five bits per row, top to bottom. The first word holds four rows, the second three.
    "const uvec2 font[] = uvec2[]("
    "uvec2(0x00000u,0x0000u)," /*   */
    "uvec2(0xace2eu,0x3a39u)," /* 0 */
    "uvec2(0x21184u,0x3884u)," /* 1 */
    "uvec2(0x1062eu,0x7d04u)," /* 2 */
    "uvec2(0x7043eu,0x7821u)," /* 3 */
    "uvec2(0x928c2u,0x085fu)," /* 4 */
    "uvec2(0xf421fu,0x7821u)," /* 5 */
    "uvec2(0xf420eu,0x3a31u)," /* 6 */
    "uvec2(0x2083fu,0x2108u)," /* 7 */
    "uvec2(0x7462eu,0x3a31u)," /* 8 */
    "uvec2(0x7c62eu,0x3821u)," /* 9 */
    "uvec2(0x00000u,0x1000u)," /* . */
    "uvec2(0xcda10u,0x4631u)," /* h */
    "uvec2(0x17c00u,0x7d04u)," /* z */
    "uvec2(0x70000u,0x0000u)," /* - */
    "uvec2(0xf463eu,0x7a31u)," /* B */
    "uvec2(0xfc62eu,0x4631u)," /* A */
    "uvec2(0x7420fu,0x7821u)," /* S */
    "uvec2(0xf421fu,0x7e10u)," /* E */
    "uvec2(0x8c62eu,0x3a31u)," /* O */
    "uvec2(0x2109fu,0x1084u)," /* T */
    "uvec2(0x84210u,0x7e10u)," /* L */
    "uvec2(0xf421fu,0x4210u)," /* F */
    "uvec2(0xf463eu,0x4210u)," /* P */
    "uvec2(0x8bc00u,0x382fu)," /* g */
    "uvec2(0xe2126u,0x2108u)," /* f */
    "uvec2(0x0b800u,0x3e2fu)," /* a */
    "uvec2(0x83c00u,0x782eu)," /* s */
    "uvec2(0x47100u,0x1928u));" /* t */
    "void main() {"
    "  ivec2 p = ivec2(gl_FragCoord.xy); uint cell = uint(p.x / 12);"
    "  uint glyph = (text.letters[cell / 4u] >> ((cell % 4u) * 8u)) & 255u;"
    "  int x = (p.x % 12) / 2; int y = (p.y - 2) / 2;"
    "  bool ink = false;"
    "  if (x < 5 && p.y >= 2 && y < 7) {"
    "    uint bits = font[glyph][y / 4];"
    "    ink = ((bits >> uint((y % 4) * 5 + 4 - x)) & 1u) != 0u;"
    "  }"
    "  color = vec4(vec3(ink ? 0.96 : 0.12), 1.0);"
    "}";

/* The graphics menu and the meter (hz_menu.h): one draw per line of text, nothing when both are closed. The line's letters
 * (their numbers in vk_menu_font.inc) and its look are push constants. No array is indexed by a variable anywhere: a
 * 64-entry constant table read with one came out as scrambled letters on the Switch 2 driver, so the letters' pixels come
 * from ifs and selects. Everything is laid out in 720p pixels; `s` is the scale in halves (2 = 720p, 3 = 1080p). */
#include "vk_menu_font.inc"
/* The spare, when that shader is refused (menu_plain): the 5x7 capitals of 0.0.17, known to work on the console. */
#define MENU_PLAIN_GLSL \
    "uvec2 glyph(uint g) {" \
    "  switch (g) {" \
    "case 1u: return uvec2(0x21084u,0x1004u);" \
    "case 2u: return uvec2(0x0014au,0x0000u);" \
    "case 3u: return uvec2(0x52beau,0x2beau);" \
    "case 4u: return uvec2(0x751e4u,0x13c5u);" \
    "case 5u: return uvec2(0x20b38u,0x0e68u);" \
    "case 6u: return uvec2(0x45288u,0x3655u);" \
    "case 7u: return uvec2(0x00084u,0x0000u);" \
    "case 8u: return uvec2(0x42082u,0x0888u);" \
    "case 9u: return uvec2(0x10888u,0x2082u);" \
    "case 10u: return uvec2(0x75480u,0x0095u);" \
    "case 11u: return uvec2(0xf9080u,0x0084u);" \
    "case 12u: return uvec2(0x00000u,0x2084u);" \
    "case 13u: return uvec2(0xf8000u,0x0000u);" \
    "case 14u: return uvec2(0x00000u,0x3180u);" \
    "case 15u: return uvec2(0x20820u,0x0208u);" \
    "case 16u: return uvec2(0xace2eu,0x3a39u);" \
    "case 17u: return uvec2(0x21184u,0x3884u);" \
    "case 18u: return uvec2(0x1062eu,0x7d04u);" \
    "case 19u: return uvec2(0x1105fu,0x3a21u);" \
    "case 20u: return uvec2(0x928c2u,0x085fu);" \
    "case 21u: return uvec2(0x0fa1fu,0x3a21u);" \
    "case 22u: return uvec2(0xf4106u,0x3a31u);" \
    "case 23u: return uvec2(0x2083fu,0x2108u);" \
    "case 24u: return uvec2(0x7462eu,0x3a31u);" \
    "case 25u: return uvec2(0x7c62eu,0x3041u);" \
    "case 26u: return uvec2(0x03180u,0x018cu);" \
    "case 27u: return uvec2(0x03180u,0x208cu);" \
    "case 28u: return uvec2(0x82082u,0x0888u);" \
    "case 29u: return uvec2(0x07c00u,0x001fu);" \
    "case 30u: return uvec2(0x08888u,0x2082u);" \
    "case 31u: return uvec2(0x1062eu,0x1004u);" \
    "case 32u: return uvec2(0x6862eu,0x3ab5u);" \
    "case 33u: return uvec2(0xfc62eu,0x4631u);" \
    "case 34u: return uvec2(0xf463eu,0x7a31u);" \
    "case 35u: return uvec2(0x8422eu,0x3a30u);" \
    "case 36u: return uvec2(0x8c65cu,0x7251u);" \
    "case 37u: return uvec2(0xf421fu,0x7e10u);" \
    "case 38u: return uvec2(0xf421fu,0x4210u);" \
    "case 39u: return uvec2(0xbc22eu,0x3e31u);" \
    "case 40u: return uvec2(0xfc631u,0x4631u);" \
    "case 41u: return uvec2(0x2108eu,0x3884u);" \
    "case 42u: return uvec2(0x10847u,0x3242u);" \
    "case 43u: return uvec2(0xc5251u,0x4654u);" \
    "case 44u: return uvec2(0x84210u,0x7e10u);" \
    "case 45u: return uvec2(0xad771u,0x4631u);" \
    "case 46u: return uvec2(0xae631u,0x4633u);" \
    "case 47u: return uvec2(0x8c62eu,0x3a31u);" \
    "case 48u: return uvec2(0xf463eu,0x4210u);" \
    "case 49u: return uvec2(0x8c62eu,0x3655u);" \
    "case 50u: return uvec2(0xf463eu,0x4654u);" \
    "case 51u: return uvec2(0x7420fu,0x7821u);" \
    "case 52u: return uvec2(0x2109fu,0x1084u);" \
    "case 53u: return uvec2(0x8c631u,0x3a31u);" \
    "case 54u: return uvec2(0x8c631u,0x1151u);" \
    "case 55u: return uvec2(0xac631u,0x2ab5u);" \
    "case 56u: return uvec2(0x22a31u,0x462au);" \
    "case 57u: return uvec2(0x22a31u,0x1084u);" \
    "case 58u: return uvec2(0x2083fu,0x7e08u);" \
    "case 59u: return uvec2(0x4210eu,0x3908u);" \
    "case 60u: return uvec2(0x22200u,0x0022u);" \
    "case 61u: return uvec2(0x1084eu,0x3842u);" \
    "case 62u: return uvec2(0x04544u,0x0000u);" \
    "case 63u: return uvec2(0x00000u,0x7c00u);" \
    "  }" \
    "  return uvec2(0u);" \
    "}"
#define MENU_HEAD_GLSL \
    "#version 450\n" \
    "layout(push_constant) uniform Line { uvec4 l0; uvec4 l1; uvec4 l2; uvec4 a; uvec4 b; } line;" \
    "layout(location=0) out vec4 color;\n"
#define MENU_LINE_GLSL \
    "uint pick(uvec4 v, uint k) { return k == 0u ? v.x : k == 1u ? v.y : k == 2u ? v.z : v.w; }" \
    "void main() {" \
    "  int s = int(line.a.y >> 28);" \
    "  ivec2 p = (ivec2(gl_FragCoord.xy) - ivec2(int(line.a.x & 0xffffu), int(line.a.x >> 16))) * 2 / s;" \
    "  uint st = line.a.y & 15u, edge = (line.a.y >> 4) & 15u;" \
    "  int split = int((line.a.y >> 8) & 255u), bar = int((line.a.y >> 16) & 255u);" \
    "  int w = int(line.a.z & 0xffffu), h = int(line.a.z >> 16), bx = int(line.a.w & 0xffffu), bw = int(line.a.w >> 16);" \
    "  float u = float(p.x) / float(w), v = float(p.y) / float(h);" \
    "  vec3 cyan = vec3(0.33, 0.84, 1.0), bg = vec3(0.035, 0.050, 0.100), fg = vec3(0.84, 0.88, 0.95), val = vec3(0.55, 0.82, 1.0);" \
    "  if (st == 1u) { fg = cyan;" \
    "    if (p.y == h - 3 && p.x >= 20 && p.x < w - 12) bg = p.x < 84 ? cyan : vec3(0.10, 0.16, 0.28); }" \
    "  else if (st == 2u) { bg = mix(vec3(0.09, 0.36, 0.64), vec3(0.06, 0.17, 0.38), u); fg = vec3(1.0); val = fg; if (p.x < 5) bg = cyan; }" \
    "  else if (st == 3u) { bg = mix(vec3(0.46, 0.32, 0.05), vec3(0.26, 0.17, 0.04), u); fg = vec3(1.0, 0.93, 0.70); val = vec3(1.0, 0.84, 0.25);" \
    "    if (p.x < 5) bg = val; }" \
    "  else if (st == 4u) { bg = mix(vec3(0.05, 0.11, 0.22), vec3(0.02, 0.03, 0.07), v); fg = vec3(1.0); val = cyan;" \
    "    if (p.y >= h - 2) bg = mix(cyan, vec3(0.10, 0.16, 0.40), u); }" \
    "  else if (st == 5u) { bg = vec3(0.022, 0.032, 0.066); fg = vec3(0.66, 0.72, 0.84); }" \
    "  else if (st == 6u) { bg = mix(vec3(0.84, 0.16, 0.12), vec3(0.62, 0.09, 0.10), v); fg = vec3(1.0); }" \
    "  else if (st == 7u) { bg = mix(vec3(0.10, 0.42, 0.72), vec3(0.06, 0.28, 0.54), v); fg = vec3(1.0); }" \
    "  if (p.x == 0 || p.x == w - 1 || (edge == 1u && p.y == 0) || (edge == 2u && p.y == h - 1)) bg = vec3(0.16, 0.30, 0.48);" \
    "  if (st == 8u) bg = cyan; else if (st == 9u) bg = vec3(0.10, 0.15, 0.26);" \
    "  if (bar > 0 && p.x >= bx && p.x < bx + bw && p.y >= 4 && p.y < h - 4) {" \
    "    vec3 load = st != 0u ? cyan : bar > 90 ? vec3(1.0, 0.30, 0.22) : bar > 70 ? vec3(1.0, 0.78, 0.24) : vec3(0.26, 0.84, 0.62);" \
    "    bg = (p.x - bx) * 100 < (bar - 1) * bw ? load : vec3(0.13, 0.17, 0.26);" \
    "  }" \
    "  float ink = 0.0; vec3 c = fg;" \
    "  int x = p.x - 8, y = p.y - (h - 22) / 2;" \
    "  if (x >= 0 && y >= 0 && y < 22) {" \
    "    uint cell = uint(x / 12);" \
    "    if (cell < 48u) {" \
    "      uint g = (pick(cell < 16u ? line.l0 : cell < 32u ? line.l1 : line.l2, (cell / 4u) % 4u) >> ((cell % 4u) * 8u)) & 255u;" \
    "      if (split > 0 && int(cell) >= split) c = val;"
/* bit 24 of a.y: the meter, which lets the game show through its background; letters stay solid and bars nearly so */
#define MENU_END_GLSL \
    "    }" \
    "  }" \
    "  float solid = (line.a.y & 0x1000000u) == 0u ? 1.0 : bar > 0 && p.x >= bx && p.x < bx + bw && p.y >= 4 && p.y < h - 4 ? 0.88 : st >= 6u ? 0.85 : 0.68;" \
    "  color = vec4(mix(bg, c, ink), mix(solid, 1.0, ink));" \
    "}"
#define MENU_SMOOTH_GLSL(font) \
    MENU_HEAD_GLSL font "\n" MENU_LINE_GLSL \
    "      if (g > 0u) {" \
    "        uvec4 k = glyph(g * 5u + uint(y / 5)); uint r = uint(y % 5);" \
    "        uint bits = r == 4u ? (k.x >> 24) | (k.y >> 24) << 8 | (k.z >> 24) << 16 : pick(k, r);" \
    "        ink = float((bits >> uint((x % 12) * 2)) & 3u) / 3.0;" \
    "      }" \
    MENU_END_GLSL
static const char menu_fragment[] = MENU_SMOOTH_GLSL(MENU_FONT_LATIN_GLSL);
static const char menu_fragment_russian[] = MENU_SMOOTH_GLSL(MENU_FONT_RUSSIAN_GLSL);
/* Half a Chinese character, over a line already drawn: there are too many of them for a shader, so each draw brings its own
 * pixels in the push constants (menu_wide), and its colour, line and cell in the last three words. */
static const char menu_fragment_wide[] =
    MENU_HEAD_GLSL
    "uint pick(uvec4 v, uint k) { return k == 0u ? v.x : k == 1u ? v.y : k == 2u ? v.z : v.w; }"
    "void main() {"
    "  uint look = line.b.z, at = line.b.w;"
    "  ivec2 p = (ivec2(gl_FragCoord.xy) - ivec2(int(line.b.y & 0xffffu), int(line.b.y >> 16))) * 2 / int(look >> 28);"
    "  int x = p.x - 8 - 12 * int(at & 255u), y = p.y - (int(at >> 8) - 22) / 2;"
    "  if (x < 0 || x > 11 || y < 0 || y > 21) discard;"
    "  uint i = uint(y * 12 + x), w = i >> 4;"
    "  uint bits = w < 4u ? pick(line.l0, w) : w < 8u ? pick(line.l1, w - 4u) : w < 12u ? pick(line.l2, w - 8u) : w < 16u ? pick(line.a, w - 12u) : line.b.x;"
    "  color = vec4(vec3(uvec3(look >> 16, look >> 8, look) & 255u) / 255.0, float((bits >> ((i & 15u) * 2u)) & 3u) / 3.0);"
    "}";
static const char menu_fragment_plain[] =
    MENU_HEAD_GLSL MENU_PLAIN_GLSL MENU_LINE_GLSL
    "      int gx = (x % 12) / 2, gy = y / 2 - 2;"
    "      if (gx < 5 && gy >= 0 && gy < 7) {"
    "        uvec2 k = glyph(g); uint bits = gy < 4 ? k.x : k.y;"
    "        ink = float((bits >> uint((gy % 4) * 5 + 4 - gx)) & 1u);"
    "      }"
    MENU_END_GLSL;

static VkShaderModule vk_pass_module(const char*, int, const char*);
static VkResult vk_fullscreen_pipeline(VkShaderModule, VkShaderModule, VkPipelineLayout,
                                       VkRenderPass, u32, VkPipeline*);
static VkFramebuffer vk_pass_framebuffer(VkRenderPass, const VkImageView*, u32, u32, u32);
static int s_pass_blend;        /* vk_fullscreen_pipeline: the pass goes over the picture by its alpha */
static struct {
    VkRenderPass pass;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkPipelineLayout menu_layout;
    VkPipeline menu_pipeline;
    VkPipeline wide_pipeline;   /* menu_fragment_wide, when the language is Chinese */
    int alphabet;               /* MENU_LATIN...: which row of menu_letter goes with the shader */
    int menu_plain;             /* menu_fragment_plain: capitals without accents */
    hz_menu_view menu, meter;
    VkImageView views[8];
    VkFramebuffer frames[8];
    hz_fps_window rate;
    uint32_t packed[HUD_COLUMNS / 4];
} fps_hud;

static void vk_fps_hud_drop(void)
{
    for (size_t i = 0; i < 8; ++i) {
        if (fps_hud.frames[i]) pvkDestroyFramebuffer(s_vk.device, fps_hud.frames[i], NULL);
        if (fps_hud.views[i]) pvkDestroyImageView(s_vk.device, fps_hud.views[i], NULL);
    }
    if (fps_hud.pipeline) pvkDestroyPipeline(s_vk.device, fps_hud.pipeline, NULL);
    if (fps_hud.menu_pipeline) pvkDestroyPipeline(s_vk.device, fps_hud.menu_pipeline, NULL);
    if (fps_hud.wide_pipeline) pvkDestroyPipeline(s_vk.device, fps_hud.wide_pipeline, NULL);
    if (fps_hud.menu_layout) pvkDestroyPipelineLayout(s_vk.device, fps_hud.menu_layout, NULL);
    if (fps_hud.layout) pvkDestroyPipelineLayout(s_vk.device, fps_hud.layout, NULL);
    if (fps_hud.pass) pvkDestroyRenderPass(s_vk.device, fps_hud.pass, NULL);
    memset(&fps_hud, 0, sizeof fps_hud);
}

static VkExtent2D vk_fps_hud_init(VkFormat format, VkExtent2D extent, VkImageUsageFlags usage)
{
    const char *setting = getenv("HZ_FPS_HUD");
    const int hud_hidden = setting && !strcmp(setting, "desligado");
    if (!(usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        extent.width < hud_rect.extent.width || extent.height < hud_rect.extent.height)
        return (VkExtent2D){0};
    VkAttachmentDescription attachment = {.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    VkAttachmentReference slot = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &slot};
    VkSubpassDependency deps[2] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 0},
    };
    VkRenderPassCreateInfo rp = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 2, .pDependencies = deps};
    if (pvkCreateRenderPass(s_vk.device, &rp, NULL, &fps_hud.pass) != VK_SUCCESS) goto failed;
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof fps_hud.packed};
    VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (pvkCreatePipelineLayout(s_vk.device, &layout, NULL, &fps_hud.layout) != VK_SUCCESS) goto failed;
    VkShaderModule vs = vk_pass_module(kVkPassVS, RSX_SHADER_STAGE_VERTEX, "FPS HUD vertex");
    VkShaderModule fs = vk_pass_module(hud_fragment, RSX_SHADER_STAGE_FRAGMENT, "FPS HUD fragment");
    VkResult result = vs && fs ? vk_fullscreen_pipeline(vs, fs, fps_hud.layout, fps_hud.pass, 1, &fps_hud.pipeline)
                              : VK_ERROR_INITIALIZATION_FAILED;
    if (vs) pvkDestroyShaderModule(s_vk.device, vs, NULL);
    if (fs) pvkDestroyShaderModule(s_vk.device, fs, NULL);
    if (result != VK_SUCCESS) goto failed;
    {   /* the graphics menu (hz_menu.h): its own push constants (48 letters, then the line's look) */
        VkPushConstantRange mpush = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20 * sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo ml = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &mpush};
        VkShaderModule mvs = VK_NULL_HANDLE, mfs;
        if (pvkCreatePipelineLayout(s_vk.device, &ml, NULL, &fps_hud.menu_layout) == VK_SUCCESS) {
            mvs = vk_pass_module(kVkPassVS, RSX_SHADER_STAGE_VERTEX, "menu vertex");
            const char *font = getenv("HZ_MENU_FONT");      /* plain = the spare at once */
            const int lang = hz_lang();
            fps_hud.alphabet = lang == HZ_RU ? MENU_RUSSIAN : lang == HZ_ZH ? MENU_CHINESE : MENU_LATIN;
            for (int plain = font && !strcmp(font, "plain"); mvs && plain < 2 && !fps_hud.menu_pipeline; ++plain) {
                s_pass_blend = 1;
                mfs = vk_pass_module(plain ? menu_fragment_plain : fps_hud.alphabet == MENU_RUSSIAN ? menu_fragment_russian : menu_fragment, RSX_SHADER_STAGE_FRAGMENT, "menu fragment");
                if (!mfs || vk_fullscreen_pipeline(mvs, mfs, fps_hud.menu_layout, fps_hud.pass, 1, &fps_hud.menu_pipeline) != VK_SUCCESS) {
                    fps_hud.menu_pipeline = VK_NULL_HANDLE;
                    VK_LOG("graphics menu: the %s letters' pipeline failed\n", plain ? "plain" : "smooth");
                }
                s_pass_blend = 0;
                if (mfs) pvkDestroyShaderModule(s_vk.device, mfs, NULL);
                fps_hud.menu_plain = plain;
            }
            if (fps_hud.alphabet == MENU_CHINESE && fps_hud.menu_pipeline && !fps_hud.menu_plain) {
                s_pass_blend = 1;
                mfs = vk_pass_module(menu_fragment_wide, RSX_SHADER_STAGE_FRAGMENT, "menu Chinese fragment");
                if (!mfs || vk_fullscreen_pipeline(mvs, mfs, fps_hud.menu_layout, fps_hud.pass, 1, &fps_hud.wide_pipeline) != VK_SUCCESS)
                    fps_hud.wide_pipeline = VK_NULL_HANDLE;
                s_pass_blend = 0;
                if (mfs) pvkDestroyShaderModule(s_vk.device, mfs, NULL);
            }
            if (fps_hud.alphabet != MENU_LATIN && (fps_hud.menu_plain || !fps_hud.menu_pipeline || (fps_hud.alphabet == MENU_CHINESE && !fps_hud.wide_pipeline))) {
                VK_LOG("graphics menu: no letters for its language, so it is in English\n");
                hz_lang_latin();   /* the Chinese shader has the Latin letters; the plain one too */
                fps_hud.alphabet = MENU_LATIN;
            }
        }
        if (mvs) pvkDestroyShaderModule(s_vk.device, mvs, NULL);
    }
    for (u32 i = 0; i < s_vk.sc_count; ++i) {
        VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = s_vk.sc_images[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (pvkCreateImageView(s_vk.device, &view, NULL, &fps_hud.views[i]) != VK_SUCCESS) goto failed;
        fps_hud.frames[i] = vk_pass_framebuffer(fps_hud.pass, &fps_hud.views[i], 1, extent.width, extent.height);
        if (!fps_hud.frames[i]) goto failed;
    }
    VK_LOG("FPS HUD %s (%ux%u), graphics menu %s\n", hud_hidden ? "hidden" : "active", hud_rect.extent.width,
           hud_rect.extent.height, !fps_hud.menu_pipeline ? "unavailable" : fps_hud.menu_plain ? "ready (plain letters)" : "ready");
    return hud_hidden ? (VkExtent2D){0} : hud_rect.extent;
failed:
    VK_LOG("FPS HUD unavailable for this swapchain\n");
    vk_fps_hud_drop();
    return (VkExtent2D){0};
}

/* Latin-1 to the spare's 64 capitals (ASCII 32..95 as 0..63) */
static uint32_t menu_plain_letter(unsigned char c)
{
    static const char base[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPS";
    if (c >= 0xC0) c = c == 0xF7 ? '/' : (unsigned char)base[c & 31];
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
    return c >= 32 && c < 96 ? c - 32u : 0u;
}
/* One strip of a panel, in 720p pixels. */
typedef struct { u32 x, y, w, h, style, edge, value_at, bar, bar_x, bar_w, see_through; const char *text; } vk_menu_strip;
static void vk_menu_draw(VkCommandBuffer cmd, u32 scale, const vk_menu_strip *t)
{
    uint32_t pc[20] = {0};
    const u32 x = t->x * scale / 2, y = t->y * scale / 2, w = t->w * scale / 2, h = (t->y + t->h) * scale / 2 - y;
    for (u32 i = 0; t->text && i < HZ_MENU_COLS && t->text[i]; ++i)
        pc[i / 4] |= (fps_hud.menu_plain ? menu_plain_letter((unsigned char)t->text[i]) : menu_letter[fps_hud.alphabet][(unsigned char)t->text[i]]) << (8 * (i % 4));
    pc[12] = x | y << 16;
    pc[13] = t->style | t->edge << 4 | t->value_at << 8 | t->bar << 16 | (t->see_through ? 1u << 24 : 0u) | scale << 28;
    pc[14] = t->w | t->h << 16;
    pc[15] = t->bar_x | t->bar_w << 16;
    VkViewport vp = {(float)x, (float)y, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{(int32_t)x, (int32_t)y}, {w, h}};
    pvkCmdSetViewport(cmd, 0, 1, &vp);
    pvkCmdSetScissor(cmd, 0, 1, &sc);
    pvkCmdPushConstants(cmd, fps_hud.menu_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    pvkCmdDraw(cmd, 3, 1, 0, 0);
}
/* The Chinese characters of a line already drawn, a draw for each half. */
static void vk_menu_draw_wide(VkCommandBuffer cmd, u32 scale, const vk_menu_strip *t)
{
    static const uint32_t ink[][2] = {{0xD6E0F2, 0x8CD1FF}, {0x54D6FF, 0x8CD1FF}, {0xFFFFFF, 0xFFFFFF}, {0xFFEDB3, 0xFFD640},   /* the text's and the value's colour */
                                      {0xFFFFFF, 0x54D6FF}, {0xA8B8D6, 0x8CD1FF}, {0xFFFFFF, 0x8CD1FF}, {0xFFFFFF, 0x8CD1FF}};   /* by style, as MENU_LINE_GLSL */
    const u32 x = t->x * scale / 2, y = t->y * scale / 2, w = t->w * scale / 2, h = (t->y + t->h) * scale / 2 - y;
    for (u32 i = 0; t->text && t->style < 8 && i + 1 < HZ_MENU_COLS && t->text[i]; ++i) {
        const unsigned a = (unsigned char)t->text[i], b = (unsigned char)t->text[i + 1], n = (a & 63) << 6 | (b & 63);
        if (a < 0x80 || a >= 0xC0 || b < 0xC0 || 2 * n + 1 >= sizeof menu_wide / sizeof menu_wide[0]) continue;
        for (u32 half = 0; half < 2; ++half) {
            const u32 cell = i + half, left = (8 + 12 * cell) * scale / 2;
            uint32_t pc[20];
            memcpy(pc, menu_wide[2 * n + half], sizeof menu_wide[0]);
            pc[17] = x | y << 16;
            pc[18] = ink[t->style][t->value_at && cell >= t->value_at] | scale << 28;
            pc[19] = cell | t->h << 8;
            if (left >= w) break;
            VkRect2D sc = {{(int32_t)(x + left), (int32_t)y}, {6 * scale + 1 < w - left ? 6 * scale + 1 : w - left, h}};
            pvkCmdSetScissor(cmd, 0, 1, &sc);
            pvkCmdPushConstants(cmd, fps_hud.menu_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
            pvkCmdDraw(cmd, 3, 1, 0, 0);
        }
        ++i;
    }
}
/* A text panel, one draw per line. */
static void vk_menu_panel(VkCommandBuffer cmd, VkExtent2D ext, const hz_menu_view *m)
{
    enum { CELL = 12, SIDE = 8 };
    const u32 scale = ext.height >= 1000 ? 3u : 2u, sw = ext.width * 2 / scale, sh = ext.height * 2 / scale;
    const int meter = m->place == HZ_MENU_TOP_LEFT || m->place == HZ_MENU_TOP_RIGHT;
    const u32 cols = m->cols > 0 && m->cols < HZ_MENU_COLS ? (u32)m->cols : (u32)HZ_MENU_COLS;
    const u32 width = cols * CELL + 2 * SIDE;
    u32 row_h[HZ_MENU_ROWS], height = 0, list_y = 0, list_h = 0;
    const int rows = m->rows < HZ_MENU_ROWS ? m->rows : HZ_MENU_ROWS;
    for (int r = 0; r < rows; ++r) {
        const u32 st = m->style[r];
        row_h[r] = meter ? (st == HZ_MENU_NORMAL || st == HZ_MENU_HINT ? 20u : 24u) : st == HZ_MENU_TITLE ? 38u : st == HZ_MENU_HEADER ? 30u
                 : m->place == HZ_MENU_BOTTOM ? 34u : 24u;
        if (r && st != HZ_MENU_HINT && st != HZ_MENU_CALM) { if (!list_h) list_y = height; list_h = height + row_h[r] - list_y; }
        height += row_h[r];
    }
    if (rows < 1 || width > sw || height + 20 > sh) return;
    const u32 x0 = m->place == HZ_MENU_TOP_RIGHT ? sw - width : meter ? 0u : (sw - width) / 2u;
    u32 y = meter ? 0u : m->place == HZ_MENU_BOTTOM ? sh - height - 20u : (sh - height) / 2u;
    const u32 y0 = y;
    vk_menu_strip lines[HZ_MENU_ROWS];
    pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fps_hud.menu_pipeline);
    for (int r = 0; r < rows; ++r) {
        const u32 at = m->bar_at < cols ? m->bar_at : 0u;
        vk_menu_strip t = {.x = x0, .y = y, .w = width, .h = row_h[r], .style = m->style[r], .edge = r == rows - 1 ? 2u : r ? 0u : 1u,
                           .value_at = m->value_at[r], .bar = m->bar[r], .bar_x = SIDE + at * CELL, .bar_w = (cols - at) * CELL,
                           .see_through = meter, .text = m->text[r]};
        vk_menu_draw(cmd, scale, &t);
        lines[r] = t;
        y += row_h[r];
    }
    if (m->scroll_size && m->scroll_at + m->scroll_size <= 100) {
        vk_menu_strip t = {.x = x0 + width - 6, .y = y0 + list_y, .w = 4, .h = list_h, .style = 9};
        vk_menu_draw(cmd, scale, &t);
        t.y += list_h * m->scroll_at / 100; t.h = list_h * m->scroll_size / 100; t.style = 8;
        if (t.h) vk_menu_draw(cmd, scale, &t);
    }
    if (fps_hud.wide_pipeline) {
        const VkViewport all = {0, 0, (float)ext.width, (float)ext.height, 0, 1};
        pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fps_hud.wide_pipeline);
        pvkCmdSetViewport(cmd, 0, 1, &all);
        for (int r = 0; r < rows; ++r) vk_menu_draw_wide(cmd, scale, &lines[r]);
    }
}

static int vk_fps_hud_record(VkCommandBuffer cmd, u32 index)
{
    hz_perf_frame(ps3_ft_now(), hz_guest_frame_count());
    if (!fps_hud.pipeline) return 0;
    const int show_hud = hz_menu_hud_on() != HZ_HUD_OFF && !fps_hud.menu_pipeline;   /* only when the panels cannot be drawn */
    const int show_meter = fps_hud.menu_pipeline && hz_perf_view(&fps_hud.meter);
    const int show_menu = fps_hud.menu_pipeline && hz_menu_copy(&fps_hud.menu) && fps_hud.menu.rows > 0;
    if (!show_hud && !show_menu && !show_meter) return 0;
    hz_fps_window *w = &fps_hud.rate;
    const int changed = hz_fps_update(w, ps3_ft_now(), hz_guest_frame_count(), hz_output_frame_count());
    const int show_stamps = hz_input_overlay_enabled();
    if (changed || show_stamps) {
        char text[HUD_COLUMNS + 1];
        if (show_stamps) {
            const uint64_t stamp = hz_input_stamp();
            const unsigned frame = (unsigned)(stamp >> 32) % 1000000u;
            snprintf(text, sizeof text, "F%06u F%06u E%05u B%u.%u", frame, frame,
                     (unsigned)stamp % 100000u, w->base_tenths / 10, w->base_tenths % 10);
        } else if (!w->valid) {
            snprintf(text, sizeof text, "%s BASE -- TOTAL --", HZ_VERSION);
        } else if (w->base_tenths < 1000 && w->output_tenths < 1000) {
            snprintf(text, sizeof text, "%s BASE %u.%u TOTAL %u.%u", HZ_VERSION,
                     w->base_tenths / 10, w->base_tenths % 10, w->output_tenths / 10, w->output_tenths % 10);
        } else {
            snprintf(text, sizeof text, "%s B%u T%u", HZ_VERSION, w->base_tenths / 10, w->output_tenths / 10);
        }
        static unsigned announced;
        if (announced < 3) { VK_LOG("FPS HUD%s\n", text); ++announced; }
        memset(fps_hud.packed, 0, sizeof fps_hud.packed);
        for (unsigned i = 0; text[i]; ++i) {
            const char *glyph = strchr(hud_alphabet, text[i]);
            if (glyph) fps_hud.packed[i / 4] |= (uint32_t)(glyph - hud_alphabet) << (8 * (i % 4));
        }
    }
    const VkExtent2D ext = s_vk.sc_extent;
    const VkRect2D whole = {{0, 0}, ext};
    VkRenderPassBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = fps_hud.pass, .framebuffer = fps_hud.frames[index], .renderArea = show_menu || show_meter ? whole : hud_rect};
    pvkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    if (show_hud) {
        VkViewport vp = {0, 0, hud_rect.extent.width, hud_rect.extent.height, 0, 1};
        pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fps_hud.pipeline);
        pvkCmdSetViewport(cmd, 0, 1, &vp);
        pvkCmdSetScissor(cmd, 0, 1, &hud_rect);
        pvkCmdPushConstants(cmd, fps_hud.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof fps_hud.packed, fps_hud.packed);
        pvkCmdDraw(cmd, 3, 1, 0, 0);
    }
    if (show_meter) vk_menu_panel(cmd, ext, &fps_hud.meter);
    if (show_menu) vk_menu_panel(cmd, ext, &fps_hud.menu);
    pvkCmdEndRenderPass(cmd);
    return 1;
}
