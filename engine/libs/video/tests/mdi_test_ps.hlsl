// The generated fragment stage's constant shape (rsx_fp_decompiler.c): PSConstants at set 0, binding 1.
[[vk::binding(1, 0)]] cbuffer PSConstants : register(b1) {
    float4 fp_constants[8];
    float4 fp_alpha;
};
float4 main(float4 pos : SV_Position, float4 col0 : TEXCOORD0, float4 t0 : TEXCOORD1) : SV_Target0
{
    return col0 * 0.5 + t0 * 0.03125 + fp_constants[2] * 0.25 + fp_constants[5] * 0.125 + fp_alpha * 0.125;
}
