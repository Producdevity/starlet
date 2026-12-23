#pragma once

#include "starlet/gx/vertex.hpp"

namespace starlet::gx {

using TransformVector = std::array<float, 4>;
enum class TransformDiffuse : std::uint8_t { none, signed_, clamped };
enum class TransformAttenuation : std::uint8_t { none, spot, specular };
struct TransformChannel {
    bool enabled = false;
    bool material_vertex = false;
    bool ambient_vertex = false;
    std::uint8_t light_mask = 0;
    TransformDiffuse diffuse = TransformDiffuse::none;
    TransformAttenuation attenuation = TransformAttenuation::none;
};
struct TransformTexGen {
    std::uint8_t type = 0;
    std::uint8_t source_row = 0;
    bool input_abc1 = false;
    bool projected = false;
    bool normalize = false;
    std::uint8_t post_row = 0;
    // Type 1 (emboss): the earlier texgen it offsets and the light that sets the offset.
    std::uint8_t emboss_source = 0;
    std::uint8_t emboss_light = 0;
};
struct TransformPipeline {
    // RGB0, RGB1, A0, A1 (XF 0x100e..0x1011).
    std::array<TransformChannel, 4> channels{};
    std::array<TransformTexGen, 8> texgens{};
    std::uint8_t color_count = 0;
    std::uint8_t texgen_count = 0;
    std::uint8_t computed_colors = 0;
    std::uint8_t raster_colors = 3;
    std::uint8_t normal_components = 0;
    std::uint8_t vertex_colors = 0;
    std::uint8_t vertex_texcoords = 0;
    bool orthographic = false;
    bool dual_texture = false;
    bool clipping_disabled = false;
    // The vertices have no normal; TransformUniforms::latched_normal replaces it.
    bool latched_normal = false;
};
struct TransformLight {
    TransformVector color{}; // RGBA in 0..255.
    TransformVector angle{};
    TransformVector distance{};
    TransformVector position{};
    TransformVector direction{}; // Already negated by GXInitLightDir.
};
// Holds three std140 blocks of generate_transform_glsl: GXMatrices (position, normal), GXPost (post)
// and GXTransform (projection to latched_normal). Each starts at a multiple of 256, the largest
// GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT. Only the CPU evaluator reads viewport.
struct alignas(16) TransformUniforms {
    std::array<TransformVector, 64> position{};
    std::array<TransformVector, 32> normal{};
    std::array<TransformVector, 64> post{};
    std::array<TransformVector, 2> projection{}; // XF 0x1020..0x1025, then two zeros.
    std::array<TransformVector, 2> ambient{}; // RGBA in 0..255.
    std::array<TransformVector, 2> material{};
    std::array<TransformLight, 8> lights{};
    // Normal, binormal and tangent last received by the XF; see latest_normal.
    std::array<TransformVector, 3> latched_normal{};
    std::array<TransformVector, 2> viewport{}; // sx,sy,sz,ox / oy,oz,0,0.
};
// Rows of GXMatrices in TransformUniforms: position rows 0-63, normal rows 64-95.
inline constexpr unsigned transform_matrix_rows = 96;
inline constexpr std::size_t transform_matrix_bytes = transform_matrix_rows * 16;
inline constexpr std::size_t transform_post_offset = 96 * 16, transform_post_bytes = 64 * 16;
inline constexpr std::size_t transform_shared_offset = 160 * 16, transform_shared_bytes = 49 * 16;
// The GXMatrices row of the normal matrix that goes with position matrix row pn.
inline constexpr unsigned transform_normal_row(unsigned pn) { return 64 + pn % 32; }
struct TransformSnapshot {
    const TransformPipeline pipeline;
    const TransformUniforms uniforms;
    const std::uint64_t state_revision;
};
enum class TransformError {
    none, state_mismatch, unsupported_state, missing_input, invalid_matrix,
    invalid_input, unsupported_arithmetic
};
struct TransformStatus {
    TransformError error = TransformError::none;
    std::string message;
    explicit operator bool() const { return error == TransformError::none; }
};
struct TransformCapture {
    TransformStatus status;
    std::shared_ptr<const TransformSnapshot> snapshot;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// Call inside CommandSink::draw with that draw's vertices. Matrix rows past the end of XF memory,
// non-finite inputs and a needed normal, binormal or tangent missing from the vertices are errors.
// raster_colors: the colour channels TEV reads, as bits.
TransformCapture capture_transform(const State&, const VertexSnapshot&, std::uint8_t raster_colors = 3);
// capture_transform's pipeline alone, without looking at vertex, matrix or light values.
// latched_components: how many normal components (3 or 9) the XF holds from an earlier vertex, for
// a layout without its own.
TransformStatus capture_transform_pipeline(const State&, const VertexLayout&, std::uint8_t raster_colors,
                                           TransformPipeline&, std::uint8_t latched_components = 0);
// Beyond transforming the position: for lighting, emboss, or a texgen from position or NBT.
bool transform_reads_object_space(const TransformPipeline&);
// The vertex colour (0 or 1) the channel reads, or 2 for white.
unsigned transform_vertex_color_source(const TransformPipeline&, unsigned channel);
// For batched pipelines: moves the register material of every unlit channel into the vertex colour.
// Returns the moved channels (bits RGB0, RGB1, A0, A1); if any, both vertex colours are present.
std::uint8_t transform_vertex_materials(TransformPipeline&);
// The channels (bits RGB0, RGB1, A0, A1) whose material is the XF register.
std::uint8_t transform_register_materials(const TransformPipeline&);
bool transform_reads_normal_matrix(const TransformPipeline&);
// As bits. The vertex stage declares GXPost only when nonzero.
std::uint64_t transform_post_rows(const TransformPipeline&);
// Writes the GXTransform lanes the pipeline reads, except latched_normal. Other lanes keep their
// value, so blocks built over the same previous one compare equal when only unread lanes changed.
void direct_transform_shared(const State&, const TransformPipeline&, TransformUniforms&);
// Copies the XF's matrices, lights and registers without validation. Writes every byte.
void direct_transform_uniforms(const State&, TransformUniforms&);

// The GX equations in float32; rounding is unverified against hardware (docs/GX-model.md).
enum class TransformArithmetic : std::uint8_t { float32_candidate_v1 = 1 };
struct TransformOutput {
    std::array<float, 3> eye_position{};
    std::array<float, 3> normal{}; // Normalized; zero without lighting.
    TransformVector gx_clip{};
    TransformVector gles_clip{};
    std::array<TransformVector, 2> colors{}; // 0..1; set for computed_colors only.
    std::array<std::array<float, 3>, 8> texcoords{}; // S, T and Q, undivided.
};
struct TransformEvaluation {
    TransformStatus status;
    TransformOutput output;
    explicit operator bool() const { return static_cast<bool>(status); }
};
TransformEvaluation evaluate_transform(const TransformPipeline&, const TransformUniforms&,
                                       const ExpandedVertex&, TransformArithmetic);
// The snapshot must outlive the evaluator.
class TransformEvaluator {
public:
    TransformEvaluator(const TransformSnapshot&, TransformArithmetic);
    const TransformStatus& status() const { return status_; }
    TransformEvaluation evaluate(const ExpandedVertex&) const;
private:
    const TransformSnapshot& snapshot_;
    TransformStatus status_;
    bool lighting_normal_ = false;
};
// Fails for a clip-disabled vertex whose clip or screen position is not finite.
TransformStatus validate_transform_clipping(const TransformPipeline&, const TransformOutput&);
// Diagnostic: evaluates every vertex and fails on degenerate or overflowing arithmetic.
TransformStatus validate_transform_vertices(const TransformSnapshot&, const VertexSnapshot&,
                                            TransformArithmetic);
struct TransformShader {
    TransformStatus status;
    std::vector<std::uint8_t> key; // Versioned; leaves out uniforms and matrix indices.
    std::string source;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// GLES 3.1 vertex stage; docs/GX-model.md lists the preconditions on its input values.
// Uniform blocks: GXTransform at binding 0, GXInstances at 1, GXMatrices at 2, GXPost at 3.
// Attributes: position 0, N/B/T 1-3, RGBA 4-5, ST 6-13, and at 14 a uvec3 of GXMatrices rows, one per
// byte: PN,TEX0,TEX1,NRM / TEX2-4 / TEX5-7.
// batched: eye-space positions, and the TEV registers per vertex at 1-3 and 15, output as flat
// gx_register0..3. The pipeline must not read object space (transform_reads_object_space).
// affine: texgens whose q is always 1, output as vec2. compact: 16-bit colour outputs.
// instanced: three position and three normal matrix rows per instance from GXInstances; no emboss.
// fog: batched only; type | orthographic << 3. Outputs the factor at the vertex's depth as gx_fog.
inline constexpr unsigned transform_instance_limit = 128;
inline constexpr unsigned transform_instance_rows = 6;
TransformShader generate_transform_glsl(const TransformPipeline&, TransformArithmetic, bool include_source = true,
                                        bool batched = false, std::uint8_t affine = 0, bool compact = false,
                                        bool instanced = false, std::uint8_t fog = 0);

} // namespace starlet::gx
