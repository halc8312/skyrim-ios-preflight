// SPDX-License-Identifier: GPL-3.0-only
// Horizontal RGB LUT and the game's optional gamma ramp share one image.
// RGB red runs across a tile, green runs down it and blue selects the tile.
vec3 skyrimPresetColor(vec3 rgb) {
  ivec2 dim = textureSize(s_gamma, 0);
  float n = float(dim.y - 1);
  vec3 p = clamp(rgb, 0.0, 1.0) * (n - 1.0);
  vec2 a = vec2(floor(p.b)*n + p.r + 0.5, p.g + 0.5);
  vec2 b = vec2(min(floor(p.b) + 1.0, n - 1.0)*n + p.r + 0.5, a.y);
  vec3 color = mix(textureLod(s_gamma, a / vec2(dim), 0.0).rgb,
                   textureLod(s_gamma, b / vec2(dim), 0.0).rgb, fract(p.b));
  float len = round(texelFetch(s_gamma, ivec2(0, dim.y - 1), 0).a * 65535.0);
  if (len > 0.0) {
    vec3 u = clamp(color * len, vec3(0.5), vec3(len - 0.5)) / float(dim.x);
    float v = (n + 0.5) / float(dim.y);
    color = vec3(textureLod(s_gamma, vec2(u.r,v), 0.0).r,
                 textureLod(s_gamma, vec2(u.g,v), 0.0).g,
                 textureLod(s_gamma, vec2(u.b,v), 0.0).b);
  }
  return color;
}
