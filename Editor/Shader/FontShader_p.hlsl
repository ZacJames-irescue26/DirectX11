
struct PSInput
{
    float4 outPosition : SV_POSITION;
    float2 OutTexCoord : TEXCOORD;
};

cbuffer Projection : register(b0)
{
    float4x4 proj;
    float3 color;
}


Texture2D fonttexture : register(t0);
SamplerState fontSamplerState : SAMPLER : register(s0);

float4 main(PSInput input) : SV_TARGET
{
    float sampled = fonttexture.Sample(fontSamplerState, input.OutTexCoord).r;
    return float4(color, 1.0f) * sampled;
}