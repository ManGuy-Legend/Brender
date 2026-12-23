/* brender-eval: Blender's own scene evaluation (dependency graph, modifiers, geometry nodes, drivers, particles, ...),
 * render pipeline and compositor behind a pipe. Registers itself as a render engine that hands every evaluated view layer
 * to Brender and returns its passes.
 *
 * Linked with Blender's libraries and therefore under the GPL, version 2 or later.
 *
 * brender-eval.exe pipe-name */

#include "Stream.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <tuple>

#include "MEM_guardedalloc.h"

#include "CLG_log.h"

#include "DNA_action_types.h"
#include "DNA_anim_types.h"
#include "DNA_camera_types.h"
#include "DNA_curves_types.h"
#include "DNA_fluid_types.h"
#include "DNA_genfile.h"
#include "DNA_image_types.h"
#include "DNA_layer_types.h"
#include "DNA_light_types.h"
#include "DNA_material_types.h"
#include "DNA_mesh_types.h"
#include "DNA_meshdata_types.h"
#include "DNA_modifier_types.h"
#include "DNA_node_types.h"
#include "DNA_object_types.h"
#include "DNA_particle_types.h"
#include "DNA_pointcloud_types.h"
#include "DNA_scene_types.h"
#include "DNA_volume_types.h"
#include "DNA_world_types.h"

#include "BLI_fftw.hh"
#include "BLI_iterator.hh"
#include "BLI_listbase.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_path_utils.hh"
#include "BLI_string.hh"
#include "BLI_system.hh"
#include "BLI_task_c.hh"
#include "BLI_math_matrix.hh"
#include "BLI_threads.hh"

#include "BKE_addon.h"
#include "BKE_anim_data.hh"
#include "BKE_appdir.hh"
#include "BKE_attribute.hh"
#include "BKE_blender.hh"
#include "BKE_bpath.hh"
#include "BKE_brush.hh"
#include "BKE_camera.h"
#include "BKE_compositor.hh"
#include "BKE_callbacks.hh"
#include "BKE_context.hh"
#include "BKE_cpp_types.hh"
#include "BKE_curves.hh"
#include "BKE_customdata.hh"
#include "BKE_duplilist.hh"
#include "BKE_fcurve.hh"
#include "BKE_global.hh"
#include "BKE_icons.hh"
#include "BKE_idprop.hh"
#include "BKE_idtype.hh"
#include "BKE_image.hh"
#include "BKE_keyconfig.h"
#include "BKE_layer.hh"
#include "BKE_lib_id.hh"
#include "BKE_library.hh"
#include "BKE_main.hh"
#include "BKE_main_namemap.hh"
#include "BKE_material.hh"
#include "BKE_mesh.h"
#include "BKE_mesh.hh"
#include "BKE_mesh_wrapper.hh"
#include "BKE_modifier.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"
#include "BKE_object.hh"
#include "BKE_particle.h"
#include "BKE_report.hh"
#include "BKE_scene.hh"
#include "BKE_shader_fx.hh"
#include "BKE_sound.hh"
#include "BKE_studiolight.h"
#include "BKE_subdiv.hh"
#include "BKE_vfont.hh"
#include "BKE_volume.hh"

#include "BLF_api.hh"
#include "BLT_lang.hh"
#include "BLO_writefile.hh"

#include "ANIM_action.hh"
#include "ANIM_animdata.hh"

#include "COM_init.hh"

#include "DEG_depsgraph.hh"
#include "DEG_depsgraph_query.hh"

#include "ED_datafiles.h"
#include "ED_node.hh"
#include "ED_space_api.hh"

#include "FN_init.hh"

#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

#include "MOV_util.hh"

#include "NOD_register.hh"

#include "RE_engine.h"
#include "RE_pipeline.h"
#include "RE_texture.h"

#include "RNA_access.hh"
#include "RNA_define.hh"
#include "RNA_path.hh"
#include "RNA_prototypes.hh"

#include "SEQ_modifier.hh"

#include "WM_api.hh"
#include "WM_types.hh"

#include "BPY_extern_python.hh"

namespace blender {

static HANDLE g_pipe = INVALID_HANDLE_VALUE;
static Main *g_main = nullptr;
static bool g_cancelled = false;
static bool g_connection_lost = false;
static bool g_is_animation = false;
static std::string g_folder; /* For volume grids, which go through files. */
static std::vector<std::string> g_warnings;

static void warn(const std::string &w)
{
  if (std::find(g_warnings.begin(), g_warnings.end(), w) == g_warnings.end()) {
    g_warnings.push_back(w);
  }
}

static std::string id_name(const ID *id)
{
  return id ? std::string(DEG_get_original_id(id)->name) : std::string();
}

/* -------------------------------------------------------------------- */
/* Values of animated and driven properties. */

static void add_paths(const Span<const FCurve *> curves, std::set<std::pair<std::string, int>> &paths)
{
  for (const FCurve *fcu : curves) {
    if (fcu->rna_path_ptr) {
      paths.emplace(fcu->rna_path_ptr, fcu->array_index);
    }
  }
}

static void add_strip_paths(const ListBaseT<NlaStrip> &strips, std::set<std::pair<std::string, int>> &paths)
{
  for (const NlaStrip &strip : strips) {
    if (strip.act) {
      const animrig::Action &action = strip.act->wrap();
      add_paths(animrig::fcurves_for_action_slot(action, strip.action_slot_handle), paths);
    }
    add_strip_paths(strip.strips, paths);
  }
}

static bool write_values(stream::Writer &w, const std::string &name, const ID *orig, ID *eval, const float ctime)
{
  const AnimData *adt = BKE_animdata_from_id(orig);
  if (!adt) {
    return false;
  }
  std::set<std::pair<std::string, int>> paths;
  add_paths(animrig::fcurves_for_assigned_action(adt), paths);
  for (const NlaTrack &track : adt->nla_tracks) {
    add_strip_paths(track.strips, paths);
  }
  for (const FCurve &fcu : adt->drivers) {
    if (fcu.rna_path_ptr) {
      paths.emplace(fcu.rna_path_ptr, fcu.array_index);
    }
  }
  if (paths.empty()) {
    return false;
  }
  w.str(name);
  const size_t count_at = w.reserve<uint32_t>();
  uint32_t count = 0;
  const PointerRNA id_ptr = RNA_id_pointer_create(eval);
  for (const auto &[path, index] : paths) {
    PointerRNA ptr;
    PropertyRNA *prop;
    if (!RNA_path_resolve_property(&id_ptr, path.c_str(), &ptr, &prop)) {
      /* Cycles is an add-on that is not here, so nothing evaluates its properties. */
      if (path.rfind("cycles", 0) == 0) {
        for (const FCurve *fcu : animrig::fcurves_for_assigned_action(adt)) {
          if (fcu->rna_path_ptr && path == fcu->rna_path_ptr && fcu->array_index == index) {
            w.str(path);
            w.put(int32_t(index));
            w.put(double(evaluate_fcurve(fcu, ctime)));
            count++;
          }
        }
      }
      continue;
    }
    const bool is_array = RNA_property_array_check(prop);
    if (is_array && index >= RNA_property_array_length(&ptr, prop)) {
      continue;
    }
    double value;
    switch (RNA_property_type(prop)) {
      case PROP_BOOLEAN:
        value = is_array ? RNA_property_boolean_get_index(&ptr, prop, index) : RNA_property_boolean_get(&ptr, prop);
        break;
      case PROP_INT:
        value = is_array ? RNA_property_int_get_index(&ptr, prop, index) : RNA_property_int_get(&ptr, prop);
        break;
      case PROP_FLOAT:
        value = is_array ? RNA_property_float_get_index(&ptr, prop, index) : RNA_property_float_get(&ptr, prop);
        break;
      case PROP_ENUM:
        value = RNA_property_enum_get(&ptr, prop);
        break;
      default:
        continue;
    }
    w.str(path);
    w.put(int32_t(index));
    w.put(value);
    count++;
  }
  w.fill(count_at, count);
  return true;
}

static void write_animation(stream::Writer &w, Depsgraph *depsgraph)
{
  const float ctime = DEG_get_ctime(depsgraph);
  const size_t count_at = w.reserve<uint32_t>();
  uint32_t count = 0;
  ID *id;
  FOREACH_MAIN_ID_BEGIN (g_main, id) {
    ID *eval = DEG_get_evaluated(depsgraph, id);
    if (!ELEM(GS(id->name), ID_OB, ID_LA, ID_CA, ID_WO, ID_MA, ID_NT, ID_SCE)) {
      continue;
    }
    count += write_values(w, id->name, id, eval, ctime);
    if (GS(id->name) != ID_SCE) {
      bNodeTree *tree = bke::node_tree_from_id(id), *tree_eval = bke::node_tree_from_id(eval);
      if (tree && tree_eval) {
        /* Node trees inside other data do not have a name of their own. */
        count += write_values(w, std::string(id->name) + "/tree", &tree->id, &tree_eval->id, ctime);
      }
    }
  }
  FOREACH_MAIN_ID_END;
  w.fill(count_at, count);
}

/* -------------------------------------------------------------------- */
/* Geometry. */

static void write_attributes(stream::Writer &w, const bke::AttributeAccessor &attributes, const std::set<std::string> &skip)
{
  const size_t count_at = w.reserve<uint32_t>();
  uint32_t count = 0;
  attributes.foreach_attribute([&](const bke::AttributeIter &iter) {
    if (iter.name.startswith(".") || skip.count(iter.name.c_str())) {
      return;
    }
    if (ELEM(iter.data_type, bke::AttrType::String, bke::AttrType::Int16_2D)) {
      return;
    }
    const bke::GAttributeReader reader = iter.get();
    if (!reader) {
      return;
    }
    const CPPType &type = reader.varray.type();
    w.str(iter.name);
    w.put(uint8_t(iter.domain == bke::AttrDomain::Point  ? stream::POINT :
                  iter.domain == bke::AttrDomain::Edge   ? stream::EDGE :
                  iter.domain == bke::AttrDomain::Face   ? stream::FACE :
                  iter.domain == bke::AttrDomain::Corner ? stream::CORNER :
                                                           stream::CURVE));
    w.put(uint8_t(iter.data_type));
    const bool single = reader.varray.is_single();
    w.put(uint8_t(single));
    const size_t n = single ? 1 : size_t(reader.varray.size());
    w.put(uint64_t(n * size_t(type.size)));
    const size_t at = w.data.size();
    w.data.resize(at + n * size_t(type.size));
    if (single) {
      alignas(64) char value[256];
      BLI_assert(type.size <= int64_t(sizeof(value)));
      reader.varray.get_internal_single(value);
      memcpy(w.data.data() + at, value, size_t(type.size));
    }
    else if (n) {
      const GVArraySpan span(reader.varray);
      memcpy(w.data.data() + at, span.data(), n * size_t(type.size));
    }
    count++;
  });
  w.fill(count_at, count);
}

static void texture_space(const Mesh &mesh, float3 &loc, float3 &size)
{
  BKE_mesh_texspace_get(const_cast<Mesh *>(&mesh), loc, size);
  for (int i = 0; i < 3; i++) {
    size[i] = size[i] != 0.0f ? 0.5f / size[i] : 0.0f;
  }
  loc = loc * size - float3(0.5f);
}

static void write_mesh(stream::Writer &w, const Mesh &mesh)
{
  const Span<float3> positions = mesh.vert_positions();
  w.array(positions.data(), positions.size(), sizeof(float3));
  w.array(mesh.corner_verts().data(), mesh.corner_verts().size(), sizeof(int));
  w.array(mesh.corner_tris().data(), mesh.corner_tris().size(), sizeof(int3));
  w.array(mesh.corner_tri_faces().data(), mesh.corner_tri_faces().size(), sizeof(int));
  const bke::MeshNormalDomain domain = mesh.normals_domain();
  const Span<float3> normals = domain == bke::MeshNormalDomain::Point ? mesh.vert_normals() :
                               domain == bke::MeshNormalDomain::Face  ? mesh.face_normals() :
                                                                        mesh.corner_normals();
  w.put(uint8_t(domain == bke::MeshNormalDomain::Point ? stream::N_POINT :
                domain == bke::MeshNormalDomain::Face  ? stream::N_FACE :
                                                         stream::N_CORNER));
  w.array(normals.data(), normals.size(), sizeof(float3));

  /* Generated coordinates are the ones before deformation. */
  float3 loc, size;
  texture_space(mesh, loc, size);
  const float3 *orco = static_cast<const float3 *>(CustomData_get_layer(&mesh.vert_data, CD_ORCO));
  float3 orco_loc, orco_size;
  BKE_mesh_texspace_get(const_cast<Mesh *>(mesh.texcomesh ? mesh.texcomesh : &mesh), orco_loc, orco_size);
  Array<float3> generated(positions.size());
  for (const int i : positions.index_range()) {
    generated[i] = (orco ? orco_loc + orco[i] * orco_size : positions[i]) * size - loc;
  }
  w.array(generated.data(), generated.size(), sizeof(float3));
  w.array(mesh.edges().data(), mesh.edges().size(), sizeof(int2));

  w.str(mesh.active_or_default_uv_map_name());
  w.str(mesh.default_uv_map_name());
  w.str(mesh.default_color_attribute ? mesh.default_color_attribute : "");
  write_attributes(w, mesh.attributes(), {"position", "custom_normal"});
}

struct HairData {
  Vector<float3> positions, generated;
  Vector<float> radii;
  Vector<int> offsets, materials;
  std::vector<Vector<float2>> uvs;
};

static float shape_radius(const float shape, const float root, const float tip, const float time)
{
  float radius = 1.0f - time;
  if (shape < 0.0f) {
    radius = powf(radius, 1.0f + shape);
  }
  else if (shape > 0.0f) {
    radius = powf(radius, 1.0f / (1.0f - shape));
  }
  return radius * (root - tip) + tip;
}

static bool is_hair_system(const ModifierData &md)
{
  if (md.type != eModifierType_ParticleSystem || !(md.mode & eModifierMode_Render)) {
    return false;
  }
  const ParticleSettings *part = reinterpret_cast<const ParticleSystemModifierData &>(md).psys->part;
  return part && part->ren_as == PART_DRAW_PATH && part->type == PART_HAIR;
}

static void particle_hair(Object &ob, const Mesh &mesh, const Vector<std::string> &uv_names, const bool with_uvs, HairData &hair)
{
  const float4x4 to_object = math::invert(ob.object_to_world());
  float3 loc, size;
  texture_space(mesh, loc, size);
  hair.offsets.append(0);
  hair.uvs.resize(uv_names.size());
  for (ModifierData &md : ob.modifiers) {
    if (!is_hair_system(md)) {
      continue;
    }
    ParticleSystemModifierData *psmd = reinterpret_cast<ParticleSystemModifierData *>(&md);
    ParticleSystem *psys = psmd->psys;
    const ParticleSettings *part = psys->part;
    int steps = (1 << part->ren_step) + 1;
    if (part->kink == PART_KINK_SPIRAL) {
      steps += part->kink_extra_steps;
    }
    const float root = part->rad_scale * 0.5f * part->rad_root, tip = part->rad_scale * 0.5f * part->rad_tip;
    const int first = part->childtype != 0 && psys->totchild != 0 ? psys->totpart : 0;
    for (int i = first; i < psys->totpart + psys->totchild; i++) {
      const int64_t start = hair.positions.size();
      Vector<float, 64> lengths;
      float length = 0;
      for (int step = 0; step < steps; step++) {
        float3 co(0.0f);
        BKE_particle_co_hair(psys, &ob, i, step, co);
        co = math::transform_point(to_object, co);
        if (step) {
          length += math::distance(co, hair.positions.last());
        }
        hair.positions.append(co);
        lengths.append(length);
      }
      for (int step = 0; step < steps; step++) {
        float r = shape_radius(part->shape, root, tip, length > 0 ? std::min(lengths[step] / length, 1.0f) : 0.0f);
        if ((part->shape_flag & PART_SHAPE_CLOSE_TIP) && step == steps - 1) {
          r = 0;
        }
        hair.radii.append(r);
      }
      hair.generated.append(hair.positions[start] * size - loc);
      hair.materials.append(std::max(part->omat - 1, 0));
      hair.offsets.append(int(hair.positions.size()));
      if (with_uvs) {
        ParticleData *pa = psys->particles ? &psys->particles[i < psys->totpart ? i : std::max(psys->totpart - 1, 0)] : nullptr;
        for (const int64_t u : uv_names.index_range()) {
          float2 uv(0.0f);
          BKE_particle_uv_on_emitter(psys, nullptr, psmd, pa, i, int(u), uv);
          hair.uvs[size_t(u)].append(uv);
        }
      }
    }
  }
}

static Vector<std::string> uv_map_names(const Mesh &mesh)
{
  Vector<std::string> names;
  for (const StringRef name : mesh.uv_map_names()) {
    names.append(name);
  }
  return names;
}

/* Curves share one layout, whether they come from particles or curves objects. */
static void write_particle_hair(stream::Writer &w, Object &ob, const Mesh &mesh)
{
  HairData hair;
  const Vector<std::string> uv_names = uv_map_names(mesh);
  particle_hair(ob, mesh, uv_names, true, hair);
  w.array(hair.positions.data(), hair.positions.size(), sizeof(float3));
  w.array(hair.radii.data(), hair.radii.size(), sizeof(float));
  w.array(hair.offsets.data(), hair.offsets.size(), sizeof(int));
  w.array(hair.materials.data(), hair.materials.size(), sizeof(int));
  w.array(hair.generated.data(), hair.generated.size(), sizeof(float3));
  w.str(uv_names.is_empty() ? std::string() : std::string(mesh.default_uv_map_name()));
  w.put(uint32_t(uv_names.size()));
  for (const int64_t u : uv_names.index_range()) {
    w.str(uv_names[u]);
    w.put(uint8_t(stream::CURVE));
    w.put(uint8_t(bke::AttrType::Float2));
    w.put(uint8_t(0));
    w.array(hair.uvs[size_t(u)].data(), size_t(hair.uvs[size_t(u)].size()) * sizeof(float2), 1);
  }
}

static void write_curves(stream::Writer &w, const bke::CurvesGeometry &curves)
{
  const Span<float3> positions = curves.positions();
  w.array(positions.data(), positions.size(), sizeof(float3));
  const VArraySpan<float> radii = *curves.attributes().lookup_or_default<float>("radius", bke::AttrDomain::Point, 0.005f);
  w.array(radii.data(), radii.size(), sizeof(float));
  const Span<int> offsets = curves.offsets();
  w.array(offsets.data(), offsets.size(), sizeof(int));
  w.array(nullptr, 0, sizeof(int));
  Array<float3> generated(curves.curves_num());
  for (const int i : generated.index_range()) {
    generated[i] = positions[offsets[i]];
  }
  w.array(generated.data(), generated.size(), sizeof(float3));
  w.str("");
  write_attributes(w, curves.attributes(), {"position", "radius"});
}

static void write_points(stream::Writer &w, const PointCloud &points)
{
  const Span<float3> positions = points.positions();
  w.array(positions.data(), positions.size(), sizeof(float3));
  const VArraySpan<float> radii(points.radius());
  w.array(radii.data(), radii.size(), sizeof(float));
  write_attributes(w, points.attributes(), {"position", "radius"});
}

static FluidDomainSettings *gas_domain(const Object &ob)
{
  for (const ModifierData &md : ob.modifiers) {
    if (md.type == eModifierType_Fluid && (md.mode & eModifierMode_Render)) {
      const FluidModifierData &fmd = reinterpret_cast<const FluidModifierData &>(md);
      if ((fmd.type & MOD_FLUID_TYPE_DOMAIN) && fmd.domain && fmd.domain->type == FLUID_DOMAIN_TYPE_GAS) {
        return fmd.domain;
      }
    }
  }
  return nullptr;
}

/* Grids of a gas simulation: name, channels, size, matrix to object space and values. */
static void write_gas(stream::Writer &w, Object &ob, FluidDomainSettings &domain, const int frame)
{
  w.str("");
  w.put(domain.clipping);
  const size_t count_at = w.reserve<uint32_t>();
  uint32_t count = 0;
  if (frame >= domain.cache_frame_start && frame <= domain.cache_frame_end) {
    PointerRNA ptr = RNA_pointer_create_discrete(&ob.id, RNA_FluidDomainSettings, &domain);
    float3 loc, size;
    texture_space(*id_cast<const Mesh *>(ob.data), loc, size);
    const std::tuple<const char *, const char *, int> grids[] = {{"density", "density_grid", 1}, {"color", "color_grid", 4}, {"flame", "flame_grid", 1}, {"heat", "heat_grid", 1}, {"temperature", "temperature_grid", 1}, {"velocity", "velocity_grid", 3}};
    for (const auto &[name, property, channels] : grids) {
      const bool coarse = STREQ(name, "velocity") || STREQ(name, "heat");
      const int scale = !coarse && (domain.flags & FLUID_DOMAIN_USE_NOISE) ? domain.noise_scale : 1;
      const int3 res = int3(domain.res) * scale;
      const size_t n = size_t(res.x) * size_t(res.y) * size_t(res.z) * size_t(channels);
      PropertyRNA *prop = RNA_struct_find_property(&ptr, property);
      if (!n || !prop || size_t(RNA_property_array_length(&ptr, prop)) != n) {
        continue;
      }
      std::vector<float> values(n);
      RNA_property_float_get_array(&ptr, prop, values.data());
      w.str(name);
      w.put(int32_t(channels));
      w.put(res);
      /* Values are at the cell centers of a box that fills the texture space. */
      float4x4 m = float4x4::identity();
      for (int i = 0; i < 3; i++) {
        const float s = size[i] != 0.0f ? 1.0f / size[i] : 0.0f;
        m[i][i] = s / float(res[i]);
        m[3][i] = (loc[i] + 0.5f / float(res[i])) * s;
      }
      w.put(m);
      w.array(values.data(), values.size(), sizeof(float));
      count++;
    }
  }
  w.fill(count_at, count);
}

/* -------------------------------------------------------------------- */
/* Objects. */

using ObjectKey = std::tuple<std::string, std::string, std::vector<int>, bool>;

struct Instance {
  Object *ob, *parent, *real;
  const DupliObject *dupli;
};

/* Calls `fn` for everything the render engine has to draw, in a stable order. */
template<typename Fn> static void foreach_instance(Depsgraph *depsgraph, const Fn &fn)
{
  DEGObjectIterSettings settings{};
  settings.depsgraph = depsgraph;
  settings.flags = DEG_OBJECT_ITER_FOR_RENDER_ENGINE_FLAGS;
  DEGObjectIterData data{};
  data.settings = &settings;
  data.graph = depsgraph;
  data.flag = int(settings.flags);
  ITER_BEGIN (DEG_iterator_objects_begin, DEG_iterator_objects_next, DEG_iterator_objects_end, &data, Object *, ob) {
    const int visible = BKE_object_visibility(ob, data.eval_mode);
    const bool is_dupli = data.dupli_object_current != nullptr;
    const Instance instance{ob, is_dupli ? data.dupli_parent : ob, is_dupli ? data.dupli_object_current->ob : ob, data.dupli_object_current};
    if (visible & OB_VISIBLE_SELF) {
      fn(instance, false);
    }
    if ((visible & OB_VISIBLE_PARTICLES) && ob->type == OB_MESH) {
      for (const ModifierData &md : ob->modifiers) {
        if (is_hair_system(md)) {
          fn(instance, true);
          break;
        }
      }
    }
  }
  ITER_END;
}

static ObjectKey object_key(const Instance &i, const bool hair)
{
  std::vector<int> ids;
  if (i.dupli) {
    ids.assign(i.dupli->persistent_id, i.dupli->persistent_id + ARRAY_SIZE(i.dupli->persistent_id));
  }
  return {id_name(&i.parent->id), id_name(&i.real->id), ids, hair};
}

static ID *geometry_data(const Object &ob)
{
  if (ob.type == OB_MESH && ob.data) {
    return &BKE_mesh_wrapper_ensure_subdivision(id_cast<Mesh *>(ob.data))->id;
  }
  return ob.data;
}

/* What Attribute nodes read from objects and their instancer, for any material. */
static std::vector<std::string> attribute_names_of(const bool view_layer)
{
  std::set<std::string> names;
  auto add = [&](bNodeTree *tree) {
    if (!tree || tree->type != NTREE_SHADER) {
      return;
    }
    for (const bNode &node : tree->nodes) {
      if (node.type_legacy == SH_NODE_ATTRIBUTE) {
        const NodeShaderAttribute &attribute = *static_cast<const NodeShaderAttribute *>(node.storage);
        if (view_layer) {
          if (attribute.type == SHD_ATTRIBUTE_VIEW_LAYER) {
            names.insert(attribute.name);
          }
        }
        else if (attribute.type == SHD_ATTRIBUTE_OBJECT || attribute.type == SHD_ATTRIBUTE_INSTANCER) {
          names.insert((attribute.type == SHD_ATTRIBUTE_INSTANCER ? "I" : "O") + std::string(attribute.name));
        }
      }
    }
  };
  ID *id;
  FOREACH_MAIN_ID_BEGIN (g_main, id) {
    if (GS(id->name) == ID_NT) {
      add(id_cast<bNodeTree *>(id));
    }
    else if (ELEM(GS(id->name), ID_MA, ID_LA, ID_WO)) {
      add(bke::node_tree_from_id(id));
    }
  }
  FOREACH_MAIN_ID_END;
  return {names.begin(), names.end()};
}

/* The renderer cannot read movies, so it gets the frames that image nodes show. */
static void write_movies(stream::Writer &w, const int cfra)
{
  std::set<std::pair<std::string, int>> done;
  const size_t count_at = w.reserve<uint32_t>();
  uint32_t count = 0;
  auto add = [&](bNodeTree *tree) {
    if (!tree || tree->type != NTREE_SHADER) {
      return;
    }
    for (bNode &node : tree->nodes) {
      Image *image = ELEM(node.type_legacy, SH_NODE_TEX_IMAGE, SH_NODE_TEX_ENVIRONMENT) ? id_cast<Image *>(node.id) : nullptr;
      if (!image || image->source != IMA_SRC_MOVIE) {
        continue;
      }
      ImageUser user = node.type_legacy == SH_NODE_TEX_IMAGE ? static_cast<NodeTexImage *>(node.storage)->iuser : static_cast<NodeTexEnvironment *>(node.storage)->iuser;
      const int frame = BKE_image_user_frame_get(&user, cfra, nullptr);
      if (!done.emplace(image->id.name, frame).second) {
        continue;
      }
      BKE_image_user_frame_calc(image, &user, cfra);
      void *lock = nullptr;
      ImBuf *ibuf = BKE_image_acquire_ibuf(image, &user, &lock);
      if (ibuf && !ibuf->byte_data() && ibuf->float_data()) {
        IMB_byte_from_float(ibuf);
      }
      if (ibuf && ibuf->byte_data()) {
        w.str(image->id.name);
        w.put(int32_t(frame));
        w.put(int32_t(ibuf->x));
        w.put(int32_t(ibuf->y));
        w.array(ibuf->byte_data(), size_t(ibuf->x) * size_t(ibuf->y) * 4, 1);
        count++;
      }
      BKE_image_release_ibuf(image, ibuf, lock);
    }
  };
  ID *id;
  FOREACH_MAIN_ID_BEGIN (g_main, id) {
    if (GS(id->name) == ID_NT) {
      add(id_cast<bNodeTree *>(id));
    }
    else if (ELEM(GS(id->name), ID_MA, ID_LA, ID_WO)) {
      add(bke::node_tree_from_id(id));
    }
  }
  FOREACH_MAIN_ID_END;
  w.fill(count_at, count);
}

/* A setting of Cycles, stored as custom property because its add-on is not here. */
static double cycles_number(const IDProperty *root, const char *name, const double fallback)
{
  const IDProperty *group = root ? IDP_GetPropertyFromGroup(root, "cycles") : nullptr;
  const IDProperty *prop = group && group->type == IDP_GROUP ? IDP_GetPropertyFromGroup(group, name) : nullptr;
  return prop ? IDP_coerce_to_double_or_zero(prop) : fallback;
}

static double system_number(const ID &id, const char *name, const double fallback)
{
  return cycles_number(id.system_properties, name, cycles_number(id.properties, name, fallback));
}

struct MotionObject {
  ObjectKey key;
  size_t matrices_at; /* Where the matrices of the other times go in the message. */
  int geometry;
};

struct MotionGeometry {
  size_t points = 0;
  std::vector<std::vector<float3>> steps;
  bool changed = false;
};

static Span<float3> geometry_positions(const Instance &i, const bool hair, HairData &buffer)
{
  ID *data = geometry_data(*i.ob);
  if (!data) {
    return {};
  }
  if (hair) {
    if (GS(data->name) == ID_ME) {
      particle_hair(*i.ob, *id_cast<const Mesh *>(data), {}, false, buffer);
    }
    return buffer.positions;
  }
  switch (GS(data->name)) {
    case ID_ME:
      return id_cast<const Mesh *>(data)->vert_positions();
    case ID_CV:
      return id_cast<const Curves *>(data)->geometry.wrap().positions();
    case ID_PT:
      return id_cast<const PointCloud *>(data)->positions();
    default:
      return {};
  }
}

static bool stores_denoising_data(const ViewLayer *layer)
{
  return cycles_number(layer->system_properties, "denoising_store_passes", cycles_number(layer->id_properties, "denoising_store_passes", 0)) != 0;
}

static void write_layer(stream::Writer &w, RenderEngine *engine, Depsgraph *depsgraph)
{
  Scene *scene = DEG_get_evaluated_scene(depsgraph);
  ViewLayer *layer = DEG_get_evaluated_view_layer(depsgraph);
  BKE_view_layer_synced_ensure(*g_main, scene, layer);

  /* Motion blur moves the frame itself if the shutter opens or closes on it. */
  const bool blur = (scene->r.mode & R_MBLUR) != 0 && scene->r.motion_blur_shutter > 0.0f;
  /* The Vector pass wants to know where things are one frame before and after this one. */
  const bool vectors = !blur && (layer->passflag & SCE_PASS_VECTOR) != 0;
  const bool motion = blur || vectors;
  const float shutter = vectors ? 2.0f : scene->r.motion_blur_shutter;
  const int frame = scene->r.cfra;
  const float subframe = scene->r.subframe;
  float center = float(frame) + subframe;
  if (blur && scene->r.motion_blur_position != SCE_MB_CENTER) {
    center += (scene->r.motion_blur_position == SCE_MB_START ? 0.5f : -0.5f) * shutter;
    RE_engine_frame_set(engine, int(floorf(center)), center - floorf(center));
    scene = DEG_get_evaluated_scene(depsgraph);
    layer = DEG_get_evaluated_view_layer(depsgraph);
  }

  w.str(id_name(&scene->id));
  w.str(layer->name);
  w.put(int32_t(frame));
  w.put(int32_t(engine->resolution_x));
  w.put(int32_t(engine->resolution_y));
  /* The bit of the old shadow pass stands for the denoising data. */
  w.put(int32_t((layer->passflag & ~SCE_PASS_SHADOW) | (stores_denoising_data(layer) ? SCE_PASS_SHADOW : 0)));
  w.str(id_name(id_cast<ID *>(layer->world_override ? layer->world_override : scene->world)));
  w.str(id_name(id_cast<ID *>(layer->mat_override)));
  w.put(int32_t(layer->samples));
  write_animation(w, depsgraph);

  /* Camera. The view may be shifted for stereo rendering. */
  Object *camera = RE_GetCamera(engine->re);
  camera = camera ? DEG_get_evaluated(depsgraph, camera) : scene->camera;
  w.str(camera ? id_name(&camera->id) : std::string());
  w.str(camera && camera->data ? id_name(static_cast<ID *>(camera->data)) : std::string());
  float4x4 camera_matrix = float4x4::identity();
  float shift = 0;
  float focus = 0;
  if (camera) {
    RE_engine_get_camera_model_matrix(engine, camera, false, &camera_matrix[0][0]);
    shift = RE_engine_get_camera_shift_x(engine, camera, false);
    if (camera->type == OB_CAMERA) {
      focus = BKE_camera_object_dof_distance(camera);
    }
  }
  w.put(camera_matrix);
  w.put(shift);
  w.put(focus);

  const std::vector<std::string> layer_names = attribute_names_of(true);
  w.put(uint32_t(layer_names.size()));
  for (const std::string &name : layer_names) {
    float4 value(0.0f);
    BKE_view_layer_find_rgba_attribute(DEG_get_evaluated_scene(depsgraph), DEG_get_evaluated_view_layer(depsgraph), name.c_str(), value);
    w.str(name);
    w.put(value);
  }
  const std::vector<std::string> attribute_names = attribute_names_of(false);
  w.put(uint32_t(attribute_names.size()));
  for (const std::string &name : attribute_names) {
    w.str(name);
  }

  std::map<std::pair<const void *, bool>, int> geometry_index;
  std::vector<MotionObject> moving;
  std::vector<MotionGeometry> geometry_motion;
  stream::Writer geometry(stream::LAYER); /* Follows the objects. */
  geometry.data.clear();

  /* First pass, for the number of steps, so that the space for the matrices is known. */
  int steps = 0;
  auto object_steps = [&](const Instance &i) {
    int n = 0;
    if (vectors) {
      return 1;
    }
    if (motion && system_number(i.ob->id, "use_motion_blur", 1) != 0 && system_number(i.parent->id, "use_motion_blur", 1) != 0) {
      n = std::max(1, std::max(int(system_number(i.ob->id, "motion_steps", 1)), int(system_number(i.parent->id, "motion_steps", 1))));
    }
    return std::min(n, 7);
  };
  if (vectors) {
    steps = 1;
  }
  else if (motion) {
    steps = camera ? std::clamp(int(system_number(camera->id, "motion_steps", 1)), 1, 7) : 1;
    foreach_instance(depsgraph, [&](const Instance &i, bool) { steps = std::max(steps, object_steps(i)); });
  }
  const int num_times = motion ? (2 << (steps - 1)) + 1 : 1;
  w.put(int32_t(num_times));
  const size_t camera_at = w.data.size();
  for (int t = 0; t < num_times; t++) {
    w.put(camera_matrix);
  }
  const size_t camera_values_at = w.data.size();
  for (int t = 0; t < num_times; t++) { /* Lens and focus distance. */
    w.put(camera && camera->type == OB_CAMERA ? id_cast<const Camera *>(camera->data)->lens : 50.0f);
    w.put(focus);
  }

  const size_t count_at = w.reserve<uint32_t>();
  uint32_t count = 0;
  foreach_instance(depsgraph, [&](const Instance &i, const bool hair) {
    Object &ob = *i.ob;
    ID *data = geometry_data(ob);
    if (!data) {
      return;
    }
    const bool is_light = ob.type == OB_LAMP;
    const ID_Type type = GS(data->name);
    if (!is_light && !ELEM(type, ID_ME, ID_CV, ID_PT, ID_VO)) {
      if (type == ID_GP) {
        warn("Grease Pencil objects are not rendered: " + id_name(&ob.id).substr(2));
      }
      return;
    }

    /* Geometry. */
    int index = -1;
    if (!is_light) {
      const auto key = std::make_pair(static_cast<const void *>(hair ? static_cast<const void *>(i.real) : data), hair);
      if (const auto it = geometry_index.find(key); it != geometry_index.end()) {
        index = it->second;
      }
      else {
        index = int(geometry_motion.size());
        geometry_index[key] = index;
        MotionGeometry gm;
        FluidDomainSettings *domain = type == ID_ME && !hair && data == geometry_data(*i.real) ? gas_domain(*i.real) : nullptr;
        geometry.str(id_name(data));
        if (hair) {
          geometry.put(uint8_t(stream::CURVES));
          write_particle_hair(geometry, ob, *id_cast<const Mesh *>(data));
        }
        else if (domain) {
          geometry.put(uint8_t(stream::VOLUME));
          write_gas(geometry, *i.real, *domain, frame);
        }
        else if (type == ID_ME) {
          geometry.put(uint8_t(stream::MESH));
          write_mesh(geometry, *id_cast<const Mesh *>(data));
        }
        else if (type == ID_CV) {
          geometry.put(uint8_t(stream::CURVES));
          write_curves(geometry, id_cast<const Curves *>(data)->geometry.wrap());
        }
        else if (type == ID_PT) {
          geometry.put(uint8_t(stream::POINTS));
          write_points(geometry, *id_cast<const PointCloud *>(data));
        }
        else {
          const Volume *volume = id_cast<const Volume *>(data);
          geometry.put(uint8_t(stream::VOLUME));
          std::string path;
          BKE_volume_load(volume, g_main);
          if (BKE_volume_num_grids(volume) > 0) {
            path = g_folder + "volume_" + std::to_string(index) + ".vdb";
            ReportList reports;
            BKE_reports_init(&reports, RPT_STORE);
            if (!BKE_volume_save(volume, g_main, &reports, path.c_str())) {
              path.clear();
            }
            BKE_reports_free(&reports);
          }
          if (path.empty()) {
            warn("volume is empty or cannot be read: " + id_name(&ob.id).substr(2));
          }
          geometry.str(path);
          geometry.put(volume->render.clipping);
          geometry.put(uint32_t(0));
        }
        if (motion && type != ID_VO && !domain) {
          HairData buffer;
          gm.points = size_t(geometry_positions(i, hair, buffer).size());
          gm.steps.resize(size_t(num_times));
        }
        geometry_motion.push_back(std::move(gm));
      }
    }

    w.str(id_name(&ob.id));
    w.str(id_name(&i.parent->id));
    w.str(id_name(data));
    w.put(uint8_t(is_light ? 255 : 0));
    w.put(int32_t(index));
    const float4x4 matrix = ob.object_to_world();
    const int moves = object_steps(i);
    uint32_t flags = (i.dupli ? stream::INSTANCE : 0) | (moves ? stream::MOTION : 0) | (hair ? stream::HAIR : 0);
    const Base *base = BKE_view_layer_base_find(layer, DEG_get_original(i.parent));
    if (!base) {
      base = BKE_view_layer_base_find(layer, i.parent);
    }
    if ((base && (base->flag & BASE_HOLDOUT)) || (i.parent->visibility_flag & OB_HOLDOUT)) {
      flags |= stream::HOLDOUT;
    }
    else if (base && (base->flag & BASE_INDIRECT_ONLY)) {
      flags |= stream::INDIRECT_ONLY;
    }
    if ((ob.visibility_flag | i.parent->visibility_flag) & OB_SHADOW_CATCHER) {
      flags |= stream::SHADOW_CATCHER;
    }
    w.put(int32_t(ob.visibility_flag | i.parent->visibility_flag));
    w.put(int32_t(ob.index));
    w.put(float4(ob.color));
    w.put(i.dupli ? 0.5f * float3(i.dupli->orco) - float3(0.5f) : float3(0.0f));
    w.put(i.dupli ? float2(i.dupli->uv) : float2(0.0f));
    w.put(uint32_t(i.dupli ? i.dupli->random_id : 0));

    /* Particle Info node. */
    const ParticleSystem *psys = i.dupli ? i.dupli->particle_system : nullptr;
    const bool has_particle = psys && psys->particles && i.dupli->persistent_id[0] < psys->totpart && i.dupli->persistent_id[0] >= 0;
    if (has_particle) {
      flags |= stream::PARTICLE;
    }
    w.put(flags);
    if (has_particle) {
      const ParticleData &pa = psys->particles[i.dupli->persistent_id[0]];
      w.put(float(i.dupli->persistent_id[0]));
      w.put(BKE_scene_frame_to_ctime(scene, float(scene->r.cfra)) - pa.time);
      w.put(pa.lifetime);
      w.put(pa.size);
      w.put(float3(pa.state.co));
      w.put(float3(pa.state.vel));
      w.put(float3(pa.state.ave));
    }

    /* Light linking, as sets of up to 64 collections. */
    uint64_t sets[4] = {0, ~uint64_t(0), 0, ~uint64_t(0)};
    if (const LightLinking *linking = ob.light_linking) {
      sets[0] = linking->runtime.receiver_light_set;
      sets[1] = linking->runtime.light_set_membership;
      sets[2] = linking->runtime.blocker_shadow_set;
      sets[3] = linking->runtime.shadow_set_membership;
    }
    if (const LightLinking *linking = i.parent->light_linking) {
      sets[0] = linking->runtime.receiver_light_set ? linking->runtime.receiver_light_set : sets[0];
      sets[2] = linking->runtime.blocker_shadow_set ? linking->runtime.blocker_shadow_set : sets[2];
    }
    w.put(sets);

    const int slots = is_light ? 0 : BKE_object_material_count_eval(ob, *data);
    w.put(uint32_t(slots));
    for (int s = 0; s < slots; s++) {
      const Material *material = BKE_object_material_get_eval(ob, *data, short(s + 1));
      w.str(id_name(id_cast<const ID *>(material)));
    }
    for (const std::string &name : attribute_names) {
      float4 value(0.0f);
      const bool instancer = name[0] == 'I' && i.dupli;
      BKE_object_dupli_find_rgba_attribute(&ob, instancer ? i.dupli : nullptr, instancer ? i.parent : nullptr, name.c_str() + 1, value);
      w.put(value);
    }
    if (moves) {
      moving.push_back({object_key(i, hair), w.data.size(), index});
    }
    for (int t = 0; t < num_times; t++) {
      w.put(matrix);
    }
    count++;
  });
  w.fill(count_at, count);

  /* The other times. */
  if (motion) {
    std::map<ObjectKey, const MotionObject *> by_key;
    for (const MotionObject &m : moving) {
      by_key[m.key] = &m;
    }
    for (int t = 0; t < num_times; t++) {
      const float time = center + (float(t) / float(num_times - 1) - 0.5f) * shutter;
      RE_engine_frame_set(engine, int(floorf(time)), time - floorf(time));
      Object *cam = RE_GetCamera(engine->re);
      cam = cam ? DEG_get_evaluated(depsgraph, cam) : nullptr;
      if (cam && (vectors || system_number(cam->id, "use_motion_blur", 1) != 0)) {
        RE_engine_get_camera_model_matrix(engine, cam, false, &camera_matrix[0][0]);
        w.fill(camera_at + size_t(t) * sizeof(float4x4), camera_matrix);
        if (cam->type == OB_CAMERA) {
          w.fill(camera_values_at + size_t(t) * 8, id_cast<const Camera *>(cam->data)->lens);
          w.fill(camera_values_at + size_t(t) * 8 + 4, BKE_camera_object_dof_distance(cam));
        }
      }
      foreach_instance(depsgraph, [&](const Instance &i, const bool hair) {
        const auto it = by_key.find(object_key(i, hair));
        if (it == by_key.end()) {
          return;
        }
        const MotionObject &m = *it->second;
        w.fill(m.matrices_at + size_t(t) * sizeof(float4x4), i.ob->object_to_world());
        if (m.geometry < 0 || (!vectors && system_number(i.ob->id, "use_deform_motion", 1) == 0)) {
          return;
        }
        MotionGeometry &gm = geometry_motion[size_t(m.geometry)];
        if (gm.steps.empty() || !gm.steps[size_t(t)].empty()) {
          return;
        }
        HairData buffer;
        const Span<float3> positions = geometry_positions(i, hair, buffer);
        if (size_t(positions.size()) == gm.points) {
          gm.steps[size_t(t)].assign(positions.begin(), positions.end());
        }
      });
      if (g_connection_lost) {
        return;
      }
    }
  }
  if (motion || center != float(frame) + subframe) {
    RE_engine_frame_set(engine, frame, subframe);
  }

  w.put(uint32_t(geometry_motion.size()));
  w.raw(geometry.data.data(), geometry.data.size());
  /* Positions at every time, for geometry that changes shape. */
  for (MotionGeometry &gm : geometry_motion) {
    bool complete = !gm.steps.empty() && gm.points;
    for (const auto &s : gm.steps) {
      complete = complete && !s.empty();
    }
    bool changed = false;
    if (complete) {
      for (const auto &s : gm.steps) {
        changed = changed || memcmp(s.data(), gm.steps[0].data(), s.size() * sizeof(float3)) != 0;
      }
    }
    w.put(uint8_t(changed));
    if (changed) {
      for (const auto &s : gm.steps) {
        w.array(s.data(), s.size(), sizeof(float3));
      }
    }
  }
}

/* -------------------------------------------------------------------- */
/* Render engine. */

struct PassType {
  const char *name;
  int channels;
  const char *ids;
  int flag;
  eNodeSocketDatatype type;
};

static const PassType pass_types[] = {
    {RE_PASSNAME_DEPTH, 1, "Z", SCE_PASS_DEPTH, SOCK_FLOAT},
    {RE_PASSNAME_MIST, 1, "Z", SCE_PASS_MIST, SOCK_FLOAT},
    {RE_PASSNAME_POSITION, 3, "XYZ", SCE_PASS_POSITION, SOCK_VECTOR},
    {RE_PASSNAME_NORMAL, 3, "XYZ", SCE_PASS_NORMAL, SOCK_VECTOR},
    {RE_PASSNAME_VECTOR, 4, "XYZW", SCE_PASS_VECTOR, SOCK_VECTOR},
    {RE_PASSNAME_UV, 3, "UVA", SCE_PASS_UV, SOCK_VECTOR},
    {RE_PASSNAME_INDEXOB, 1, "X", SCE_PASS_INDEXOB, SOCK_FLOAT},
    {RE_PASSNAME_INDEXMA, 1, "X", SCE_PASS_INDEXMA, SOCK_FLOAT},
    {RE_PASSNAME_EMIT, 3, "RGB", SCE_PASS_EMIT, SOCK_RGBA},
    {RE_PASSNAME_AO, 3, "RGB", SCE_PASS_AO, SOCK_RGBA},
    {RE_PASSNAME_ENVIRONMENT, 3, "RGB", SCE_PASS_ENVIRONMENT, SOCK_RGBA},
    {RE_PASSNAME_DIFFUSE_DIRECT, 3, "RGB", SCE_PASS_DIFFUSE_DIRECT, SOCK_RGBA},
    {RE_PASSNAME_DIFFUSE_INDIRECT, 3, "RGB", SCE_PASS_DIFFUSE_INDIRECT, SOCK_RGBA},
    {RE_PASSNAME_DIFFUSE_COLOR, 3, "RGB", SCE_PASS_DIFFUSE_COLOR, SOCK_RGBA},
    {RE_PASSNAME_GLOSSY_DIRECT, 3, "RGB", SCE_PASS_GLOSSY_DIRECT, SOCK_RGBA},
    {RE_PASSNAME_GLOSSY_INDIRECT, 3, "RGB", SCE_PASS_GLOSSY_INDIRECT, SOCK_RGBA},
    {RE_PASSNAME_GLOSSY_COLOR, 3, "RGB", SCE_PASS_GLOSSY_COLOR, SOCK_RGBA},
    {RE_PASSNAME_TRANSM_DIRECT, 3, "RGB", SCE_PASS_TRANSM_DIRECT, SOCK_RGBA},
    {RE_PASSNAME_TRANSM_INDIRECT, 3, "RGB", SCE_PASS_TRANSM_INDIRECT, SOCK_RGBA},
    {RE_PASSNAME_TRANSM_COLOR, 3, "RGB", SCE_PASS_TRANSM_COLOR, SOCK_RGBA},
};

/* What Cycles keeps in properties of its own, for the renderer. */
static uint32_t cycles_passes(const Scene *scene, const ViewLayer *layer)
{
  auto on = [&](const char *name, double fallback = 0) {
    return cycles_number(layer->system_properties, name, cycles_number(layer->id_properties, name, fallback)) != 0;
  };
  const bool denoise = cycles_number(scene->id.system_properties, "use_denoising", cycles_number(scene->id.properties, "use_denoising", 1)) != 0 && on("use_denoising", 1);
  return (on("use_pass_volume_direct") ? stream::VOLUME_DIRECT : 0) | (on("use_pass_volume_indirect") ? stream::VOLUME_INDIRECT : 0) |
         (on("use_pass_shadow_catcher") ? stream::CATCHER_PASS : 0) | (on("pass_debug_sample_count") ? stream::SAMPLE_COUNT : 0) | (denoise ? stream::NOISY : 0);
}

static int cryptomatte_depth(const ViewLayer *layer)
{
  return (std::clamp(int(layer->cryptomatte_levels), 1, 16) + 1) / 2;
}

static std::string cryptomatte_name(const char *type, const int i)
{
  char name[64];
  SNPRINTF(name, "Crypto%s%02d", type, i);
  return name;
}

static void engine_update_render_passes(RenderEngine *engine, Scene *scene, ViewLayer *layer)
{
  RE_engine_register_pass(engine, scene, layer, RE_PASSNAME_COMBINED, 4, "RGBA", SOCK_RGBA);
  for (const PassType &p : pass_types) {
    if (layer->passflag & p.flag) {
      RE_engine_register_pass(engine, scene, layer, p.name, p.channels, p.ids, p.type);
    }
  }
  const uint32_t passes = cycles_passes(scene, layer);
  if (passes & stream::VOLUME_DIRECT) {
    RE_engine_register_pass(engine, scene, layer, "Volume Direct", 3, "RGB", SOCK_RGBA);
  }
  if (passes & stream::VOLUME_INDIRECT) {
    RE_engine_register_pass(engine, scene, layer, "Volume Indirect", 3, "RGB", SOCK_RGBA);
  }
  if (passes & stream::CATCHER_PASS) {
    RE_engine_register_pass(engine, scene, layer, "Shadow Catcher", 3, "RGB", SOCK_RGBA);
  }
  if (passes & stream::SAMPLE_COUNT) {
    RE_engine_register_pass(engine, scene, layer, "Debug Sample Count", 1, "X", SOCK_FLOAT);
  }
  static const char *types[] = {"Object", "Material", "Asset"};
  for (int t = 0; t < 3; t++) {
    if (layer->cryptomatte_flag & (1 << t)) {
      for (int i = 0; i < cryptomatte_depth(layer); i++) {
        RE_engine_register_pass(engine, scene, layer, cryptomatte_name(types[t], i).c_str(), 4, "rgba", SOCK_RGBA);
      }
    }
  }
  if (passes & stream::NOISY || stores_denoising_data(layer)) {
    RE_engine_register_pass(engine, scene, layer, "Noisy Image", 4, "RGBA", SOCK_RGBA);
  }
  for (const ViewLayerAOV &aov : layer->aovs) {
    if ((aov.flag & AOV_CONFLICT) == 0) {
      const bool color = aov.type == AOV_TYPE_COLOR;
      RE_engine_register_pass(engine, scene, layer, aov.name, color ? 4 : 1, color ? "RGBA" : "X", color ? SOCK_RGBA : SOCK_FLOAT);
    }
  }
  for (const ViewLayerLightgroup &group : layer->lightgroups) {
    RE_engine_register_pass(engine, scene, layer, (std::string("Combined_") + group.name).c_str(), 3, "RGB", SOCK_RGBA);
  }
  if (stores_denoising_data(layer)) {
    RE_engine_register_pass(engine, scene, layer, "Denoising Normal", 3, "XYZ", SOCK_VECTOR);
    RE_engine_register_pass(engine, scene, layer, "Denoising Albedo", 3, "RGB", SOCK_RGBA);
    RE_engine_register_pass(engine, scene, layer, "Denoising Depth", 1, "Z", SOCK_FLOAT);
  }
}

static void render_view(RenderEngine *engine, Depsgraph *depsgraph)
{
  try {
    stream::Writer w(stream::LAYER);
    write_layer(w, engine, depsgraph);
    w.put(uint32_t(g_warnings.size()));
    for (const std::string &s : g_warnings) {
      w.str(s);
    }
    g_warnings.clear();
    /* Texture Coordinate nodes can refer to other objects. */
    const size_t count_at = w.reserve<uint32_t>();
    uint32_t matrices = 0;
    for (Object &original : DEG_get_bmain(depsgraph)->objects) {
      const Object *ob = DEG_get_evaluated(depsgraph, &original);
      if (ob && ob != &original) {
        w.str(id_name(&original.id));
        w.put(ob->object_to_world());
        w.str(original.lightgroup ? original.lightgroup->name : "");
        const Object *root = &original;
        while (root->parent) {
          root = root->parent;
        }
        w.str(root->id.name + 2);
        matrices++;
      }
    }
    w.fill(count_at, matrices);
    const Scene *scene = DEG_get_evaluated_scene(depsgraph);
    const ViewLayer *view_layer = DEG_get_evaluated_view_layer(depsgraph);
    w.put(uint32_t(cycles_passes(scene, view_layer)));
    w.put(int32_t(view_layer->cryptomatte_flag & VIEW_LAYER_CRYPTOMATTE_ALL));
    w.put(int32_t(cryptomatte_depth(view_layer)));
    const World *world = view_layer->world_override ? view_layer->world_override : scene->world;
    w.str(world && world->lightgroup ? world->lightgroup->name : "");
    w.put(world ? world->aodist : 10.0f);
    w.put(world ? world->aoenergy : 1.0f);
    std::vector<std::pair<std::string, bool>> aovs;
    for (const ViewLayerAOV &aov : view_layer->aovs) {
      if ((aov.flag & AOV_CONFLICT) == 0) {
        aovs.emplace_back(aov.name, aov.type == AOV_TYPE_COLOR);
      }
    }
    w.put(uint32_t(aovs.size()));
    for (const auto &[name, color] : aovs) {
      w.str(name);
      w.put(uint8_t(color));
    }
    w.put(uint32_t(BLI_listbase_count(&view_layer->lightgroups)));
    for (const ViewLayerLightgroup &group : view_layer->lightgroups) {
      w.str(group.name);
    }
    write_movies(w, scene->r.cfra);
    const std::string layer_name = view_layer->name;
    stream::send(g_pipe, w);

    stream::Reader r = stream::receive(g_pipe);
    if (r.kind != stream::PASSES) {
      g_cancelled = true;
      G.is_break = true;
      return;
    }
    const int width = r.get<int32_t>(), height = r.get<int32_t>();
    const uint32_t count = r.get<uint32_t>();
    const char *view = RE_engine_active_view_get(engine);
    /* A render region without cropping is a part of the full frame. */
    int x = 0, y = 0;
    RenderResult *full = RE_engine_get_result(engine);
    const int out_x = full ? full->rectx : width, out_y = full ? full->recty : height;
    if (full && (out_x != width || out_y != height)) {
      x = full->tilerect.xmin;
      y = full->tilerect.ymin;
    }
    RenderResult *result = RE_engine_begin_result(engine, 0, 0, out_x, out_y, layer_name.c_str(), view);
    RenderLayer *layer = result ? result->layers.first() : nullptr;
    for (uint32_t i = 0; i < count; i++) {
      const std::string name = r.str();
      const int channels = r.get<int32_t>();
      const std::vector<float> values = r.array<float>();
      RenderPass *pass = layer ? RE_pass_find_by_name(layer, name.c_str(), view) : nullptr;
      if (!pass) {
        continue;
      }
      ImBuf *ibuf = RE_RenderPassEnsureImBuf(pass);
      float *to = ibuf->float_data_for_write();
      if (!to) {
        IMB_alloc_float_pixels(ibuf, uint(pass->channels));
        to = ibuf->float_data_for_write();
      }
      for (int yy = 0; yy < pass->recty; yy++) {
        for (int xx = 0; xx < pass->rectx; xx++) {
          const int sx = xx + x, sy = yy + y;
          for (int c = 0; c < pass->channels; c++) {
            to[(size_t(yy) * size_t(pass->rectx) + size_t(xx)) * size_t(pass->channels) + size_t(c)] =
                sx < width && sy < height && c < channels ? values[(size_t(sy) * size_t(width) + size_t(sx)) * size_t(channels) + size_t(c)] : 0.0f;
          }
        }
      }
    }
    if (result) {
      RE_engine_end_result(engine, result, false, false, true);
    }
  }
  catch (const std::exception &e) {
    fprintf(stderr, "%s\n", e.what());
    g_connection_lost = true;
    G.is_break = true;
  }
}

/* A stereo scene has two views, others one without a name. */
static void engine_render(RenderEngine *engine, Depsgraph *depsgraph)
{
  std::vector<std::string> views;
  if (const RenderResult *result = RE_engine_get_result(engine)) {
    for (const RenderView &view : result->views) {
      views.push_back(view.name);
    }
  }
  if (views.empty()) {
    views.emplace_back();
  }
  for (const std::string &view : views) {
    RE_engine_active_view_set(engine, view.c_str());
    render_view(engine, depsgraph);
    if (g_cancelled || g_connection_lost) {
      break;
    }
  }
}

static RenderEngineType engine_type = {};

static void register_engine()
{
  STRNCPY(engine_type.idname, "SLOPLES");
  STRNCPY(engine_type.name, "Sloples");
  engine_type.render = engine_render;
  engine_type.update_render_passes = engine_update_render_passes;
  RE_engines_register(&engine_type);
}

/* -------------------------------------------------------------------- */
/* Commands. */

static void open_file(bContext *C, stream::Reader &r)
{
  const std::string path = r.str(), copy = r.str();
  g_folder = r.str();
  ReportList reports;
  BKE_reports_init(&reports, RPT_STORE);
  const bool ok = WM_file_read(C, path.c_str(), false, &reports);
  std::string error;
  for (const Report &report : reports.list) {
    if (report.type >= RPT_ERROR) {
      error = report.message;
    }
    else if (report.type == RPT_WARNING) {
      warn(report.message);
    }
  }
  BKE_reports_free(&reports);
  if (!ok) {
    throw std::runtime_error(error.empty() ? "cannot read " + path : error);
  }
  g_main = CTX_data_main(C);
  G.is_break = false;
  for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
    const std::string scene_name = r.str(), tree_name = r.str();
    for (Scene &scene : g_main->scenes) {
      if (scene_name == scene.id.name && scene.compositor_effects.is_empty()) {
        for (bNodeTree &tree : g_main->nodetrees) {
          if (tree_name == tree.id.name) {
            bke::compositor::new_effect(scene, "Scene Effect").node_group = &tree;
            id_us_plus(&tree.id);
          }
        }
      }
    }
  }

  char folder[FILE_MAX];
  BLI_path_split_dir_part(path.c_str(), folder);
  BKE_bpath_absolute_convert(g_main, folder, nullptr);
  BKE_library_make_local(g_main, nullptr, nullptr, false, false, false);
  if (const Scene *scene = CTX_data_scene(C); scene && !STR_ELEM(scene->r.engine, "CYCLES", "SLOPLES")) {
    warn(std::string("scene engine is ") + scene->r.engine + ", rendering with Cycles settings");
  }
  for (Scene &scene : g_main->scenes) {
    STRNCPY(scene.r.engine, "SLOPLES");
    scene.r.compositor_device = SCE_COMPOSITOR_DEVICE_CPU; /* There is no window to take a GPU context from. */
    for (ViewLayer &layer : scene.view_layers) {
      layer.layflag &= ~(SCE_LAY_GREASE_PENCIL | SCE_LAY_FRS);
    }
  }
  for (const Object &ob : g_main->objects) {
    if (ob.type == OB_GREASE_PENCIL) {
      warn("Grease Pencil objects are not rendered");
    }
  }

  /* The copy only has what Brender reads itself: settings, node trees and images. */
  const std::set<ID_Type> kept = {ID_SCE, ID_OB, ID_MA, ID_NT, ID_WO, ID_LA, ID_CA, ID_IM, ID_TE, ID_GR, ID_TXT};
  std::vector<std::pair<ListBase *, ListBase>> hidden;
  ListBase *lb;
  FOREACH_MAIN_LISTBASE_BEGIN (g_main, lb) {
    const ID *first = static_cast<const ID *>(lb->first_);
    if (first && !kept.count(GS(first->name))) {
      hidden.emplace_back(lb, *lb);
      *lb = {nullptr, nullptr};
    }
  }
  FOREACH_MAIN_LISTBASE_END;
  /* The table of names is made again when it is needed. */
  BKE_main_namemap_clear(*g_main);
  BlendFileWriteParams params{};
  params.remap_mode = BLO_WRITE_PATH_REMAP_NONE;
  const bool written = BLO_write_file(g_main, copy.c_str(), 0, &params, nullptr);
  for (auto &[list, content] : hidden) {
    *list = content;
  }
  BKE_main_namemap_clear(*g_main);
  if (!written) {
    throw std::runtime_error("cannot write " + copy);
  }
  stream::Writer w(stream::OPENED);
  w.put(uint32_t(g_warnings.size()));
  for (const std::string &s : g_warnings) {
    w.str(s);
  }
  g_warnings.clear();
  stream::send(g_pipe, w);
}

static void render_frame(stream::Reader &r)
{
  const std::string scene_name = r.str();
  Scene *scene = nullptr;
  for (Scene &s : g_main->scenes) {
    if (scene_name == s.id.name) {
      scene = &s;
    }
  }
  if (!scene) {
    throw std::runtime_error("the file has no scene");
  }
  const int frame = r.get<int32_t>();
  scene->r.xsch = r.get<int32_t>();
  scene->r.ysch = r.get<int32_t>();
  scene->r.size = r.get<int32_t>();
  const bool postprocess = r.get<uint8_t>() != 0;
  const bool animation = r.get<uint8_t>() != 0;
  const std::string camera_name = r.str();
  Object *camera = nullptr;
  if (!camera_name.empty()) {
    camera = BKE_scene_object_find_by_name(*g_main, scene, camera_name.c_str());
    if (!camera || camera->type != OB_CAMERA) {
      throw std::runtime_error("Camera not found: " + camera_name);
    }
  }
  SET_FLAG_FROM_TEST(scene->r.scemode, postprocess, R_DOCOMP);
  if (!postprocess) {
    scene->r.scemode &= ~R_DOSEQ;
  }
  SET_FLAG_FROM_TEST(scene->r.mode, animation, R_PERSISTENT_DATA);
  ReportList reports;
  BKE_reports_init(&reports, RPT_STORE);
  Render *re = RE_NewSceneRender(scene);
  RE_SetReports(re, &reports);
  G.is_break = false;
  g_cancelled = false;
  g_is_animation = animation;
  if (getenv("BRENDER_EVAL_LOG")) {
    for (const SceneCompositorEffect &effect : scene->compositor_effects) {
      fprintf(stderr, "compositor effect %s, tree %s, flags %d\n", effect.name, effect.node_group ? effect.node_group->id.name : "-", int(effect.flags));
    }
    fprintf(stderr, "compositing %d, device %d\n", bke::compositor::is_enabled(*scene, bke::compositor::ExecutionMode::Render), scene->r.compositor_device);
    CLG_type_filter_include("render", 6);
    CLG_level_set(CLG_LEVEL_INFO);
  }
  RE_RenderFrame(re, g_main, scene, nullptr, camera, frame, 0.0f, false);
  RE_SetReports(re, nullptr);
  std::string error;
  for (const Report &report : reports.list) {
    if (report.type >= RPT_ERROR) {
      error = report.message;
    }
    else if (report.type == RPT_WARNING) {
      warn(report.message);
    }
  }
  BKE_reports_free(&reports);
  if (g_connection_lost) {
    throw std::runtime_error("connection lost");
  }
  if (g_cancelled) {
    throw std::runtime_error("cancelled");
  }
  if (!error.empty()) {
    throw std::runtime_error(error);
  }

  /* The views of a stereo scene are put next to each other. */
  int num_views = 1;
  if (const RenderResult *all = RE_AcquireResultRead(re)) {
    num_views = std::max(1, int(BLI_listbase_count(&all->views)));
  }
  RE_ReleaseResult(re);
  std::vector<float4> image;
  int width = 0, height = 0;
  for (int view = 0; view < num_views; view++) {
  RenderResult result;
  RE_AcquireResultImage(re, &result, view);
  if (!result.ibuf || !result.rectx) {
    RE_ReleaseResultImage(re);
    throw std::runtime_error("nothing was rendered");
  }
  if (!result.ibuf->float_data() && result.ibuf->byte_data()) {
    IMB_float_from_byte(result.ibuf);
  }
  const float *pixels = result.ibuf->float_data();
  const int channels = result.ibuf->channels ? result.ibuf->channels : 4;
  const size_t n = size_t(result.rectx) * size_t(result.recty);
  if (view == 0) {
    width = result.rectx;
    height = result.recty;
    image.resize(n * size_t(num_views), float4(0, 0, 0, 1));
  }
  for (size_t i = 0; pixels && i < n; i++) {
    float4 &to = image[(i / size_t(width) * size_t(num_views) + size_t(view)) * size_t(width) + i % size_t(width)];
    for (int c = 0; c < std::min(channels, 4); c++) {
      to[c] = pixels[i * size_t(channels) + size_t(c)];
    }
  }
  RE_ReleaseResultImage(re);
  }
  stream::Writer w(stream::IMAGE);
  w.put(int32_t(width * num_views));
  w.put(int32_t(height));
  w.array(image.data(), image.size(), sizeof(float4));
  w.put(uint32_t(g_warnings.size()));
  for (const std::string &s : g_warnings) {
    w.str(s);
  }
  g_warnings.clear();
  stream::send(g_pipe, w);
}

}  // namespace blender

int main(int argc, const char **argv)
{
  using namespace blender;
  if (argc < 2) {
    fprintf(stderr, "usage: brender-eval pipe-name\n");
    return 1;
  }
  g_pipe = CreateFileA(argv[1], GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (g_pipe == INVALID_HANDLE_VALUE) {
    fprintf(stderr, "cannot open the pipe\n");
    return 1;
  }

  /* The same steps as Blender's main(), in background mode with factory settings. */
  MEM_init_memleak_detection();
  CLG_init();
  bContext *C = CTX_create();
  BKE_appdir_program_path_init(argv[0]);
  BLI_threadapi_init();
  BKE_blender_globals_init();
  BKE_cpp_types_init();
  fn::multi_function::register_common_functions();
  compositor::init();
  BKE_idtype_init();
  IDP_struct_type_init();
  BKE_modifier_init();
  seq::modifiers_init();
  BKE_shaderfx_init();
  BKE_volumes_init();
  DEG_register_node_types();
  BKE_callback_global_init();
  G.factory_startup = true;
  G.background = true;
  BKE_appdir_init();
  BLI_task_scheduler_init(true);
  fftw::initialize_float();
  BLI_system_max_open_files_ensure();
  IMB_init();
  MOV_init();
  RNA_init();
  RE_texture_rng_init();
  RE_engines_init();
  bke::node_system_init();
  BKE_brush_system_init();
  BKE_particle_init_rng();
  BKE_sound_force_device("None");
  BKE_vfont_builtin_register(datatoc_bfont_pfb, datatoc_bfont_pfb_size);
  BKE_sound_init_once();
  BKE_materials_init();
  WM_init(C, 1, argv);
  register_engine();

  while (true) {
    try {
      stream::Reader r = stream::receive(g_pipe);
      try {
        switch (r.kind) {
          case stream::OPEN: open_file(C, r); break;
          case stream::RENDER: render_frame(r); break;
          default: break;
        }
      }
      catch (const std::exception &e) {
        if (g_connection_lost) {
          break;
        }
        stream::Writer w(stream::FAILED);
        w.str(e.what());
        stream::send(g_pipe, w);
      }
    }
    catch (const std::exception &) {
      break;
    }
  }
  /* Brender closed the connection. Nothing here needs saving, so skip Blender's slow cleanup. */
  fflush(nullptr);
  TerminateProcess(GetCurrentProcess(), 0);
  return 0;
}
