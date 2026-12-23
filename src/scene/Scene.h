// Evaluated, renderer independent scene: everything needed to render one frame.
#pragma once
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "blend/BlendFile.h"

namespace brw {

using glm::ivec2;
using glm::ivec3;
using glm::mat3;
using glm::mat4;
using glm::uvec3;
using glm::vec2;
using glm::vec3;
using glm::vec4;

// Bits match OB_HIDE_* in reverse: set when the object is visible to that ray type.
enum RayVisibility : uint32_t {
  VIS_CAMERA = 1,
  VIS_DIFFUSE = 2,
  VIS_GLOSSY = 4,
  VIS_TRANSMISSION = 8,
  VIS_VOLUME = 16,
  VIS_SHADOW = 32,
  VIS_ALL = 63,
};

struct Pass {
  std::string name;  // As in Blender, for example "Combined" or "Depth".
  int channels = 4;
  std::vector<float> values;  // Bottom row first.
};

// Thrown after the user stopped a render.
struct RenderCancelled {};

// An attribute as Blender stores it, expanded only when a material asks for it.
struct RawAttribute {
  int type = 0;    // AttrType in Blender.
  int domain = 0;  // 0 point, 1 edge, 2 face, 3 corner, 4 curve.
  bool single = false;
  std::vector<uint8_t> data;
};
vec4 readAttribute(const RawAttribute &a, size_t i);

struct Mesh {
  std::string name;
  std::vector<vec3> positions;
  std::vector<uvec3> tris;         // Vertex indices.
  std::vector<uint32_t> triSlot;   // Material slot per triangle.
  std::vector<uint8_t> triSmooth;
  std::vector<vec3> cornerNormals; // Three per triangle.
  // Attributes expanded to three values per triangle.
  std::map<std::string, std::vector<vec4>> attributes;
  std::map<std::string, std::vector<vec4>> tangents;  // Per UV map: xyz tangent, w sign.
  std::string renderUv;
  std::string renderColor;
  std::vector<ivec2> edges;        // Empty: made from the triangles.
  std::vector<vec3> generated;     // Per vertex. Empty: made from the bounding box.
  std::map<std::string, RawAttribute> raw;
  std::vector<uvec3> triCorners;   // Corner indices and faces of the triangles, for `raw`.
  std::vector<uint32_t> triFace;
  std::vector<std::vector<vec3>> motion;  // Vertex positions at each time of Scene::times, empty when nothing moves.

  // Three values per triangle, null when there is no such attribute.
  const std::vector<vec4> *attribute(const std::string &n);
};

// Hair and other curves, as chains of points with a radius.
struct Curves {
  std::string name;
  std::vector<vec3> positions;
  std::vector<float> radii;
  std::vector<int> offsets;    // First point of each curve, and the end.
  std::vector<int> slots;      // Material slot per curve, empty for the first one.
  std::vector<vec3> generated; // Per curve.
  std::string renderUv;
  std::map<std::string, RawAttribute> raw;
  std::vector<std::vector<vec3>> motion;
};

enum class Shape { Mesh, Points, Curves };

struct Particle {
  float index = 0, age = 0, lifetime = 0, size = 0;
  vec3 location{0}, velocity{0}, angularVelocity{0};
};

struct Object {
  std::string name;
  Shape shape = Shape::Mesh;
  int mesh = -1;           // Index into Scene::meshes, points or curves.
  mat4 matrix{1.0f};
  std::vector<int> slots;  // Material index per slot.
  uint32_t visibility = VIS_ALL;
  int passIndex = 0;
  vec4 color{1.0f};
  float random = -1;       // Negative: made from the name.
  vec3 instanceGenerated{0};
  vec2 instanceUv{0};
  int particle = -1;       // Index into Scene::particles.
  bool holdout = false, shadowCatcher = false;
  int lightGroup = -1;     // Index into Scene::lightGroups.
  std::string asset;       // Its topmost parent, for Cryptomatte.
  uint64_t lightSets[4] = {0, ~uint64_t(0), 0, ~uint64_t(0)};  // Receiver, light, blocker and shadow sets of light linking.
  std::vector<vec4> values;  // Of Scene::objectAttributes.
  std::vector<mat4> motion;  // Matrix at each time of Scene::times, empty when it does not move.
};

struct Light {
  std::string name;
  int type = 0;  // DNA: 0 point, 1 sun, 2 spot, 4 area.
  mat4 matrix{1.0f};
  vec3 strength{0.0f};  // color * energy * 2^exposure * constant emission shader.
  float radius = 0, sizeX = 0, sizeY = 0, spread = 3.14159265f;
  float spotAngle = 0, spotBlend = 0, sunAngle = 0;
  uint64_t lightSets[4] = {0, ~uint64_t(0), 0, ~uint64_t(0)};
  Ref tree;  // Node tree when its light is not constant.
  bool normalize = true, softFalloff = true, castShadow = true, ellipse = false, useMis = true;
  uint32_t visibility = VIS_ALL;
  int maxBounces = 1024;
  int lightGroup = -1;
};

struct VolumeGrid {
  std::string name;
  int channels = 1;
  glm::ivec3 size{0};
  mat4 indexToWorld{1.0f};  // Maps grid voxel coordinates (cell centers at integers) to world, or to the object until placeVolume().
  std::shared_ptr<const std::vector<float>> data;
};

struct Volume {
  std::string name;
  std::vector<VolumeGrid> grids;
  int material = -1;
  mat4 matrix{1.0f};
  float densityScale = 1.0f;
  int lightGroup = -1;
  vec3 boundsMin{0}, boundsMax{0};  // World space.
  uint32_t visibility = VIS_ALL;
};

// Spheres.
struct PointCloud {
  std::string name;
  std::vector<vec3> positions;
  std::vector<float> radii;
  std::map<std::string, std::vector<vec4>> attributes;  // One value per point.
  std::vector<std::vector<vec3>> motion;
};

struct Camera {
  mat4 matrix{1.0f};
  int type = 0;  // 0 perspective, 1 orthographic.
  float lens = 50, sensorX = 36, sensorY = 24, shiftX = 0, shiftY = 0;
  int sensorFit = 0;
  float clipStart = 0.1f, clipEnd = 100.0f, orthoScale = 6;
  bool dof = false;
  float focusDistance = 10, fstop = 2.8f, bladeRotation = 0, apertureRatio = 1;
  int blades = 0;
  int panorama = 0;                      // DNA: eCamera_PanoType.
  float fisheyeFov = 3.14159265f, fisheyeLens = 10.5f, latitude[2] = {}, longitude[2] = {}, polynomial[5] = {}, cylinder[4] = {}, cylinderRadius = 1;
  std::vector<mat4> motion;              // At each time of Scene::times.
  std::vector<vec2> motionLens;          // Lens and focus distance.
};

struct Settings {
  std::string cameraOverride;  // Empty follows the file, including timeline camera markers.
  static constexpr int defaultSamples = 1024;  // Used unless the user picks another number; files keep their own in `samples`.
  int width = 1920, height = 1080, percentage = 100;
  float pixelAspectX = 1, pixelAspectY = 1;
  int samples = 4096;
  bool adaptive = true;
  float adaptiveThreshold = 0.01f;  // 0 picks one from the sample count.
  int adaptiveMinSamples = 0;       // 0 picks a number from the threshold.
  int maxBounces = 12, diffuseBounces = 4, glossyBounces = 4, transmissionBounces = 12;
  int volumeBounces = 0, transparentBounces = 8;
  int minBounces = 0, minTransparentBounces = 0;
  float blurGlossy = 1, clampDirect = 0, clampIndirect = 10;
  bool causticsReflective = true, causticsRefractive = true;
  int fastGi = 0, fastGiBounces = 1;    // 0 off, 1 replaces light after some bounces by ambient occlusion, 2 adds it.
  float filmExposure = 1, filterWidth = 1.5f;
  int filterType = 2;  // 0 box, 1 gaussian, 2 Blackman-Harris.
  bool filmTransparent = false;
  float transparentGlass = -1;  // Glass up to this roughness counts as transparent, negative for none.
  int seed = 0;
  bool denoise = false;
  int denoiser = 0;          // 0 Open Image Denoise, 1 OptiX.
  int denoisePasses = 2;     // 0 color only, 1 with albedo, 2 with albedo and normal.
  int denoisePrefilter = 2;  // For albedo and normal: 0 none, they are free of noise, 1 fast, 2 accurate.
  int denoiseQuality = 0;    // 0 high, 1 balanced, 2 fast.
  bool denoiseGpu = true;
  bool denoiseTemporal = false;  // Animations use the frames before as well, see FrameHistory.
  bool cheapVolumes = false;     // Approximate volume objects for shadows and indirect light.
  std::string viewTransform = "AgX", look = "None", display = "sRGB";
  float viewExposure = 0, viewGamma = 1;
};

struct Material {
  std::string name;
  Ref tree;  // Shader node tree, null when nodes are off.
  bool useNodes = true;
  bool bumpMapCorrection = true;
  bool transparentShadow = true;
  int emissionSampling = 1;
  int displacementMethod = 0;  // 0 bump, 1 displacement, 2 both.
  int passIndex = 0;
  vec3 baseColor{0.8f};
};

struct Scene;

// Animated values of one ID at the current frame, keyed by RNA path and array index.
class AnimValues {
 public:
  AnimValues() = default;
  AnimValues(const Ref &idBlock, float frame, Scene *scene);
  void set(const std::string &path, int index, double v) { values_[{path, index}] = v; }
  double get(const std::string &path, int index, double def) const;
  bool empty() const { return values_.empty(); }
  bool has(const std::string &path, int index) const { return values_.count({path, index}) != 0; }

 private:
  std::map<std::pair<std::string, int>, double> values_;
};

// A frame of a movie: RGBA bytes, bottom row first.
struct MovieFrame {
  int width = 0, height = 0;
  std::vector<uint8_t> pixels;
};

struct Scene {
  std::shared_ptr<BlendFile> file;
  int frame = 1;
  float fps = 24;
  int frameStart = 1, frameEnd = 250, frameStep = 1;
  std::string outputPath, outputFormat = "png";  // Where the file asks animations to be saved, as an absolute path.
  Settings settings;
  Camera camera;
  std::vector<std::string> cameraNames;
  std::string activeCamera;
  std::vector<Mesh> meshes;
  std::vector<Object> objects;
  std::vector<Light> lights;
  std::vector<Volume> volumes;
  std::vector<PointCloud> points;
  std::vector<Curves> curves;
  std::vector<Particle> particles;
  std::vector<std::string> objectAttributes;  // Read by Attribute nodes: I or O for instancer or object, then the name.
  std::map<std::string, vec4> layerAttributes;  // The same of the view layer.
  std::vector<Material> materials;
  std::map<std::string, mat4> objectMatrices;  // Of objects that Texture Coordinate nodes refer to.
  std::map<std::pair<std::string, int>, MovieFrame> movies;  // By name of the image, with ID code, and frame number.
  int materialOverride = -1;
  int times = 1;                              // Evenly spread over the time the shutter is open, for motion blur.
  std::string layer;
  int passes = 0;                             // DNA: SCE_PASS_*.
  uint32_t extraPasses = 0;                   // stream::ExtraPass.
  int cryptomatte = 0, cryptomatteDepth = 3;  // Bits for objects, materials and assets. Passes with two numbers each.
  std::vector<std::pair<std::string, bool>> aovs;  // Names, and whether they hold colors.
  std::vector<std::string> lightGroups;
  int worldLightGroup = -1;
  float aoDistance = 10, aoFactor = 1;
  bool vectors = false;                       // The times are the frames around this one, for the Vector pass.
  bool curveRibbons = true;
  int curveSubdivisions = 2;
  Ref world;
  std::map<uint64_t, AnimValues> values;      // Animated and driven values by address of the data, when `evaluated`.
  bool evaluated = false;                     // Everything comes from Blender's own evaluation.
  Ref worldTree;
  float mistStart = 0, mistDepth = 0;
  int mistType = 0;                           // DNA: eWorld_MistType.
  vec3 worldColor{0.0f};
  Ref compositor;
  std::vector<std::string> warnings;

  void warn(const std::string &w);
};

// `settingsOnly` skips objects, materials and the camera.
Scene loadScene(const std::string &path, int frame /* INT_MIN: frame stored in the file */, bool settingsOnly = false, const std::string &cameraOverride = {},
                const std::string &sceneName = {});

// Frame number shown by an image user, following BKE_image_user_frame_get. -1 when out of range.
int imageUserFrame(const Ref &iuser, int sceneFrame);
// File on disk for an image, with sequence numbering applied.
std::string imageFilePath(const Ref &image, const Ref &iuser, int sceneFrame, int tile = 1001);

vec3 blackbody(float kelvin);
void computeTangents(Mesh &mesh, const std::string &uv);
std::vector<VolumeGrid> loadVdb(const std::string &path, std::string &error);
// Moves the grids to world space and finds the bounds of the voxels above `clipping`. False when there are none.
bool placeVolume(Volume &v, float clipping);

}  // namespace brw
