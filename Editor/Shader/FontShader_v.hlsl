
struct VSInput
{
    float4 inPosTex : POSITION;
};

struct VSOutput
{
    float4 outPosition : SV_POSITION;
    float2 OutTexCoord : TEXCOORD;
};

cbuffer Projection : register(b0)
{
    float4x4 proj;
    float3 color;
}

VSOutput main(VSInput input)
{
    VSOutput output;
    output.outPosition = mul(float4(input.inPosTex.xy, 0.0f, 1.0f), proj);
    output.OutTexCoord = input.inPosTex.zw;
    return output;
}