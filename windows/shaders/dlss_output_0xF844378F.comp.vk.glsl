#version 450
// CUSTOM FILE: replaces Longshot's RGBA16F upscaler output pass (its DLSS
// picture, and its upscaler-off stretch, into the gameplay upscale's output).
// Interface kept: binding 0 the upscaler's picture, binding 1 the RGBA16F
// output, push constant the output size, constant 0 whether the picture is
// square-root encoded. Under a custom tonemapper zelda-oot-oz's AA works in
// BT.2020 and its reconstruction stores BT.709; DLSS stands in for that
// reconstruction here, so this pass brings the picture back to BT.709.
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D upscaled;
layout(binding = 1, rgba16f) uniform writeonly image2D output_image;
layout(push_constant) uniform OutputSize { ivec2 size; } output_size;
layout(constant_id = 0) const bool SQUARE_ROOT_ENCODED = true;

// The addon's settings buffer (zelda-oot-oz shared.h, RENODX_ZELDA_LONGSHOT):
// its first float is the tonemapper, 0 for Vanilla.
layout(constant_id = 112) const uint SETTINGS_ADDRESS_LO = 0u;
layout(constant_id = 113) const uint SETTINGS_ADDRESS_HI = 0u;
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer Settings { float tone_map_type; };

// RenoDX src/shaders/color/rgb.hlsl BT2020_TO_BT709_MAT, as columns.
const mat3 BT2020_TO_BT709 = mat3(
    1.660491, -0.124550475, -0.0181507634,
    -0.587641139, 1.1328999, -0.100578898,
    -0.0728498633, -0.00834942259, 1.11872966);

void main() {
  ivec2 position = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(position, output_size.size))) return;

  vec3 color;
  if (textureSize(upscaled, 0) == output_size.size) {
    color = texelFetch(upscaled, position, 0).rgb;
  } else {
    color = textureLod(upscaled, (vec2(position) + 0.5) / vec2(output_size.size), 0.0).rgb;
  }
  color = max(color, vec3(0.0));
  if (SQUARE_ROOT_ENCODED) color *= color;
  if (Settings(uvec2(SETTINGS_ADDRESS_LO, SETTINGS_ADDRESS_HI)).tone_map_type != 0.0) {
    color = BT2020_TO_BT709 * color;
  }
  imageStore(output_image, position, vec4(color, 1.0));
}
