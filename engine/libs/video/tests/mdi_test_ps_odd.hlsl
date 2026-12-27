// A PSConstants block with a float2 member: a shape the rewriter refuses, so the pixel window stays fixed.
[[vk::binding(1, 0)]] cbuffer PSConstants : register(b1) {
    float4 fp_constants[8];
    float2 fp_pair;
    float4 fp_alpha;
};
float4 main(float4 pos : SV_Position, float4 col0 : TEXCOORD0, float4 t0 : TEXCOORD1) : SV_Target0
{
    return col0 * 0.5 + t0 * 0.03125 + fp_constants[2] * 0.25 + fp_alpha * 0.125 + float4(fp_pair, 0.0, 0.0) * 0.0625;
}
