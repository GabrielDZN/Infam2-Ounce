// The generated vertex stage's constant shape (rsx_vp_decompiler.c): VPConst at set 0, binding 0.
[[vk::binding(0, 0)]] cbuffer VPConst : register(b0) {
    float4 vp_c[512];
    float4 vp_posscale;
    float4 vp_posoffset;
};
struct VSInput { float4 a0 : TEXCOORD0; };
struct VSOutput { float4 pos : SV_Position; float4 col0 : TEXCOORD0; float4 t0 : TEXCOORD1; };
VSOutput main(VSInput input)
{
    VSOutput output;
    const int dynamic_row = (int)input.a0.z;
    const float4 dynamic_constant = vp_c[dynamic_row + 2];
    const float2 cell = input.a0.xy * vp_c[0].xy + vp_c[1].xy;
    output.pos = float4(cell * vp_posscale.xy + vp_posoffset.xy, 0.0, 1.0);
    output.col0 = vp_c[7] + dynamic_constant * 0.0625;
    output.t0 = vp_c[511];
    return output;
}
