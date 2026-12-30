// Environment type 1 wind. See docs/lighting-tests.md, Replaying the palm deformation.
// SPDX-License-Identifier: MIT

float3 Rotate(float4 q, float3 p) {
  float3 t = 2 * cross(q.xyz, p);
  return p + q.w * t + cross(q.xyz, t);
}

float WindFade(float3 relative, float3 forward, float nearPlane, float radius, float rate) {
  float z = dot(relative, forward);
  if (z + radius <= nearPlane) return 1;
  float d2 = dot(relative, relative);
  float lateral = sqrt(max(0, d2 - z * z));
  float tangent = sqrt(max(0, d2 - radius * radius));
  float cosine = (z * tangent - radius * lateral) / max(d2, 1e-20);
  if (d2 < radius * radius || nearPlane > tangent * cosine) {
    float dz = nearPlane - z;
    float edge = lateral + sqrt(max(0, radius * radius - dz * dz));
    // The prepass adds the edge distance to the squared near distance before normalizing.
    cosine = nearPlane / (nearPlane * nearPlane + edge);
  }
  return saturate(1 - rate * cosine * max(nearPlane, z - radius));
}
