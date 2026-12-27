float4 main(float4 pos : SV_Position, float4 col0 : TEXCOORD0, float4 t0 : TEXCOORD1) : SV_Target0
{
    return col0 * 0.75 + t0 * 0.25;
}
