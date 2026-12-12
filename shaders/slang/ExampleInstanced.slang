//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

[vk::binding(0, 0)] cbuffer Uniforms
{
    float4x4 ViewProjection;
};

struct VertexInput_t
{
    [vk::location(0)] float3 position : POSITION;
    [vk::location(1)] float3 normal : NORMAL;
    [vk::location(5)] float4 instanceRow0 : TEXCOORD2;
    [vk::location(6)] float4 instanceRow1 : TEXCOORD3;
    [vk::location(7)] float4 instanceRow2 : TEXCOORD4;
};

struct VertexOutput_t
{
    [vk::location(0)] float4 position : SV_Position;
    [vk::location(1)] float3 normal : TEXCOORD0;
    [vk::location(2)] float3 color : COLOR0;
};

[shader("vertex")]
VertexOutput_t vertMain(VertexInput_t input)
{
    VertexOutput_t output;

    float4 p = float4(input.position, 1.0);
    float3 worldPos = float3(
        dot(input.instanceRow0, p),
        dot(input.instanceRow1, p),
        dot(input.instanceRow2, p));
    float3 worldNormal = float3(
        dot(input.instanceRow0.xyz, input.normal),
        dot(input.instanceRow1.xyz, input.normal),
        dot(input.instanceRow2.xyz, input.normal));

    float3 instancePos = float3(
        input.instanceRow0.w,
        input.instanceRow1.w,
        input.instanceRow2.w);
    float3 debugColor = frac(
        instancePos * float3(0.37, 0.53, 0.29) +
        float3(0.11, 0.07, 0.23));

    output.position = mul(float4(worldPos, 1.0), ViewProjection);
    output.normal = normalize(worldNormal);
    output.color = 0.25 + 0.75 * debugColor;

    return output;
}

[shader("fragment")]
float4 fragMain(VertexOutput_t input) : SV_Target
{
    float3 lightDir = normalize(float3(0.35, 0.75, 0.45));
    float3 normal = normalize(input.normal);
    float dotNL = dot(normal, lightDir);
    float diffuse = clamp((dotNL + 0.5) / 1.5, 0.0, 1.0);
    float lighting = 0.35 + 0.65 * diffuse;

    return float4(input.color * lighting, 1.0);
}
