// Slot 0 retains the ordinary logical draw constants. The owner supplies
// one row-major WVP per stencil volume and a per-vertex palette index.
cbuffer ShadowTransforms : register(b1)
{
	row_major float4x4 ShadowWorldViewProjection[32];
};

float4 VSShadowVolume(float3 position : POSITION, uint volume : TEXCOORD0) : SV_POSITION
{
	return mul(float4(position.xyz, 1.0f), ShadowWorldViewProjection[volume]);
}
