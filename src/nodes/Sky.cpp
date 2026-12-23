#include "Sky.h"

#include <algorithm>
#include <cmath>

#include "sky_hosek.h"
#include "sky_nishita.h"

namespace brw {

static constexpr float PI = 3.14159265358979f;

static float perez(const float *lam, float theta, float gamma)
{
  return (1 + lam[0] * std::exp(lam[1] / std::cos(theta))) * (1 + lam[2] * std::exp(lam[3] * gamma) + lam[4] * std::cos(gamma) * std::cos(gamma));
}

// The same steps as in scene/shader_nodes.cpp of Cycles.
Sky makeSky(const SkyInput &in)
{
  Sky r;
  if (in.model >= 2) {
    const float size = std::max(in.sunSize, 0.0005f);
    float bottom[3], top[3];
    r.width = 512;
    r.height = 256;
    std::vector<float> px(size_t(r.width) * size_t(r.height) * 4, 0.0f);
    if (in.model == 3) {
      SKY_multiple_scattering_precompute_sun(in.sunElevation, size, in.altitude, in.air, in.aerosol, in.ozone, bottom, top);
      SKY_multiple_scattering_precompute_texture(px.data(), 4, r.width, r.height, in.sunElevation, in.altitude, in.air, in.aerosol, in.ozone);
    }
    else {
      SKY_single_scattering_precompute_sun(in.sunElevation, size, in.altitude, in.air, in.aerosol, bottom, top);
      SKY_single_scattering_precompute_texture(px.data(), 4, r.width, r.height, in.sunElevation, in.altitude, in.air, in.aerosol, in.ozone);
    }
    r.pixels.resize(px.size() / 4);
    for (size_t i = 0; i < r.pixels.size(); i++) r.pixels[i] = vec4(px[i * 4], px[i * 4 + 1], px[i * 4 + 2], 1);
    r.constants = {vec4(bottom[0], bottom[1], bottom[2], in.sunElevation), vec4(top[0], top[1], top[2], in.sunRotation), vec4(in.sunDisc ? size : -1.0f, in.sunIntensity, -SKY_earth_intersection_angle(in.altitude), 0)};
    return r;
  }
  const vec3 d = glm::normalize(in.direction);
  float theta = std::acos(std::clamp(d.z, -1.0f, 1.0f));
  const float phi = std::atan2(d.x, d.y), T = in.turbidity, T2 = T * T;
  float k[3][9] = {}, rad[3];
  if (in.model == 0) {
    const float t2 = theta * theta, t3 = t2 * theta, chi = (4.0f / 9.0f - T / 120.0f) * (PI - 2 * theta);
    rad[0] = ((4.0453f * T - 4.9710f) * std::tan(chi) - 0.2155f * T + 2.4192f) * 0.06f;
    rad[1] = (0.00166f * t3 - 0.00375f * t2 + 0.00209f * theta) * T2 + (-0.02903f * t3 + 0.06377f * t2 - 0.03202f * theta + 0.00394f) * T + (0.11693f * t3 - 0.21196f * t2 + 0.06052f * theta + 0.25886f);
    rad[2] = (0.00275f * t3 - 0.00610f * t2 + 0.00317f * theta) * T2 + (-0.04214f * t3 + 0.08970f * t2 - 0.04153f * theta + 0.00516f) * T + (0.15346f * t3 - 0.26756f * t2 + 0.06670f * theta + 0.26688f);
    const float a[3][5][2] = {{{0.1787f, -1.4630f}, {-0.3554f, 0.4275f}, {-0.0227f, 5.3251f}, {0.1206f, -2.5771f}, {-0.0670f, 0.3703f}},
                              {{-0.0193f, -0.2592f}, {-0.0665f, 0.0008f}, {-0.0004f, 0.2125f}, {-0.0641f, -0.8989f}, {-0.0033f, 0.0452f}},
                              {{-0.0167f, -0.2608f}, {-0.0950f, 0.0092f}, {-0.0079f, 0.2102f}, {-0.0441f, -1.6537f}, {-0.0109f, 0.0529f}}};
    for (int c = 0; c < 3; c++) {
      for (int i = 0; i < 5; i++) k[c][i] = a[c][i][0] * T + a[c][i][1];
      rad[c] /= perez(k[c], 0, theta);
    }
  }
  else {
    theta = std::clamp(theta, 0.0f, PI / 2);
    SKY_ArHosekSkyModelState *state = SKY_arhosek_xyz_skymodelstate_alloc_init(double(std::clamp(T, 0.0f, 10.0f)), double(in.groundAlbedo), double(PI / 2 - theta));
    for (int c = 0; c < 3; c++) {
      for (int i = 0; i < 9; i++) k[c][i] = float(state->configs[c][i]);
      rad[c] = float(state->radiances[c]);
    }
    SKY_arhosekskymodelstate_free(state);
  }
  r.constants = {vec4(theta, phi, 0, 0), vec4(rad[0], rad[1], rad[2], 0)};
  for (int i = 0; i < 9; i++) r.constants.push_back(vec4(k[0][i], k[1][i], k[2][i], 0));
  return r;
}

std::vector<vec4> wavelengthTable()
{
  static const float t[][3] = {
      {0.0014f, 0.0000f, 0.0065f}, {0.0022f, 0.0001f, 0.0105f}, {0.0042f, 0.0001f, 0.0201f}, {0.0076f, 0.0002f, 0.0362f},
      {0.0143f, 0.0004f, 0.0679f}, {0.0232f, 0.0006f, 0.1102f}, {0.0435f, 0.0012f, 0.2074f}, {0.0776f, 0.0022f, 0.3713f},
      {0.1344f, 0.0040f, 0.6456f}, {0.2148f, 0.0073f, 1.0391f}, {0.2839f, 0.0116f, 1.3856f}, {0.3285f, 0.0168f, 1.6230f},
      {0.3483f, 0.0230f, 1.7471f}, {0.3481f, 0.0298f, 1.7826f}, {0.3362f, 0.0380f, 1.7721f}, {0.3187f, 0.0480f, 1.7441f},
      {0.2908f, 0.0600f, 1.6692f}, {0.2511f, 0.0739f, 1.5281f}, {0.1954f, 0.0910f, 1.2876f}, {0.1421f, 0.1126f, 1.0419f},
      {0.0956f, 0.1390f, 0.8130f}, {0.0580f, 0.1693f, 0.6162f}, {0.0320f, 0.2080f, 0.4652f}, {0.0147f, 0.2586f, 0.3533f},
      {0.0049f, 0.3230f, 0.2720f}, {0.0024f, 0.4073f, 0.2123f}, {0.0093f, 0.5030f, 0.1582f}, {0.0291f, 0.6082f, 0.1117f},
      {0.0633f, 0.7100f, 0.0782f}, {0.1096f, 0.7932f, 0.0573f}, {0.1655f, 0.8620f, 0.0422f}, {0.2257f, 0.9149f, 0.0298f},
      {0.2904f, 0.9540f, 0.0203f}, {0.3597f, 0.9803f, 0.0134f}, {0.4334f, 0.9950f, 0.0087f}, {0.5121f, 1.0000f, 0.0057f},
      {0.5945f, 0.9950f, 0.0039f}, {0.6784f, 0.9786f, 0.0027f}, {0.7621f, 0.9520f, 0.0021f}, {0.8425f, 0.9154f, 0.0018f},
      {0.9163f, 0.8700f, 0.0017f}, {0.9786f, 0.8163f, 0.0014f}, {1.0263f, 0.7570f, 0.0011f}, {1.0567f, 0.6949f, 0.0010f},
      {1.0622f, 0.6310f, 0.0008f}, {1.0456f, 0.5668f, 0.0006f}, {1.0026f, 0.5030f, 0.0003f}, {0.9384f, 0.4412f, 0.0002f},
      {0.8544f, 0.3810f, 0.0002f}, {0.7514f, 0.3210f, 0.0001f}, {0.6424f, 0.2650f, 0.0000f}, {0.5419f, 0.2170f, 0.0000f},
      {0.4479f, 0.1750f, 0.0000f}, {0.3608f, 0.1382f, 0.0000f}, {0.2835f, 0.1070f, 0.0000f}, {0.2187f, 0.0816f, 0.0000f},
      {0.1649f, 0.0610f, 0.0000f}, {0.1212f, 0.0446f, 0.0000f}, {0.0874f, 0.0320f, 0.0000f}, {0.0636f, 0.0232f, 0.0000f},
      {0.0468f, 0.0170f, 0.0000f}, {0.0329f, 0.0119f, 0.0000f}, {0.0227f, 0.0082f, 0.0000f}, {0.0158f, 0.0057f, 0.0000f},
      {0.0114f, 0.0041f, 0.0000f}, {0.0081f, 0.0029f, 0.0000f}, {0.0058f, 0.0021f, 0.0000f}, {0.0041f, 0.0015f, 0.0000f},
      {0.0029f, 0.0010f, 0.0000f}, {0.0020f, 0.0007f, 0.0000f}, {0.0014f, 0.0005f, 0.0000f}, {0.0010f, 0.0004f, 0.0000f},
      {0.0007f, 0.0002f, 0.0000f}, {0.0005f, 0.0002f, 0.0000f}, {0.0003f, 0.0001f, 0.0000f}, {0.0002f, 0.0001f, 0.0000f},
      {0.0002f, 0.0001f, 0.0000f}, {0.0001f, 0.0000f, 0.0000f}, {0.0001f, 0.0000f, 0.0000f}, {0.0001f, 0.0000f, 0.0000f},
      {0.0000f, 0.0000f, 0.0000f},
  };
  std::vector<vec4> r;
  for (const auto &x : t) r.push_back(vec4(x[0], x[1], x[2], 0));
  return r;
}

std::vector<vec4> spectralColors()
{
  static const float d65[] = {
      49.9755f, 52.3118f, 54.6482f, 68.7015f, 82.7549f, 87.1204f, 91.486f,  92.4589f, 93.4318f,
      90.057f,  86.6823f, 95.7736f, 104.865f, 110.936f, 117.008f, 117.41f,  117.812f, 116.336f,
      114.861f, 115.392f, 115.923f, 112.367f, 108.811f, 109.082f, 109.354f, 108.578f, 107.802f,
      106.296f, 104.79f,  106.239f, 107.689f, 106.047f, 104.405f, 104.225f, 104.046f, 102.023f,
      100.0f,   98.1671f, 96.3342f, 96.0611f, 95.788f,  92.2368f, 88.6856f, 89.3459f, 90.0062f,
      89.8026f, 89.5991f, 88.6489f, 87.6987f, 85.4936f, 83.2886f, 83.4939f, 83.6992f, 81.863f,
      80.0268f, 80.1207f, 80.2146f, 81.2462f, 82.2778f, 80.281f,  78.2842f, 74.0027f, 69.7213f,
      70.6652f, 71.6091f, 72.979f,  74.349f,  67.9765f, 61.604f,  65.7448f, 69.8856f, 72.4863f,
      75.087f,  69.3398f, 63.5927f, 55.0054f, 46.4182f, 56.6118f, 66.8054f, 65.0941f, 63.3828f,
  };
  std::vector<vec4> r = wavelengthTable();
  for (size_t i = 0; i < r.size(); i++) r[i].w = d65[i] * 0.03785528242588043212890625f;
  return r;
}

}  // namespace brw
