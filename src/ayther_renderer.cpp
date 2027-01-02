// ---------------------------------------------------------------------------
// AytherRenderer — the motor's visual layer (R3). See ayther_renderer.h.
//
// R3.1: renders the emulator frame + resolved HD tiles into the offscreen image
// (blit-based, the same pipeline that used to target the swapchain in the
// player main loop). Leaves the offscreen in its public shader-read handoff
// layout for the frontend to sample or transition temporarily for presentation.
// ---------------------------------------------------------------------------
#include "ayther_element_scene.h"
#include "ayther_env.h"
#include "log.h"
#include <ayther/ayther_renderer.h>

#include "ayther_core_ffi.h" // AytherTileSub, AyArchive
#include "ayther_layers.h"   // R-4 (): stack de capas
#include "ayther_session.h"  // FrameView
#include "runtime_options.h"
#include "session/band_carry.h"
#include "session/frame_composability.h"
#include "session/raster_bands.h"
#include "session/texture_residency.h"
#include "session/vdp_sprite_order.h"
#include "vulkan_backend/tile_tex_cache.h"
#include "vulkan_backend/vk_indexed_plane.h"
#include "vulkan_backend/vk_render_target.h"
#include "vulkan_backend/vk_sprite.h"
#include "vulkan_backend/vk_texture.h"
#include <ayther/engine/vulkan_interop.hpp>

#include <vk_mem_alloc.h> // buffer de readback (export MP4)

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib> // getenv (tope de uploads, )
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

namespace ayther {
namespace {

// One image-layout transition.
void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout oldL,
                   VkImageLayout newL, VkAccessFlags srcA, VkAccessFlags dstA,
                   VkPipelineStageFlags srcS, VkPipelineStageFlags dstS) {
  VkImageMemoryBarrier b{};
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.oldLayout = oldL;
  b.newLayout = newL;
  b.srcAccessMask = srcA;
  b.dstAccessMask = dstA;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cmd, srcS, dstS, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// Blit a source texture (in SHADER_READ_ONLY) to `count` regions of `dst`
// (which must be in TRANSFER_DST). The source is transitioned SRC→back once
// around all regions — repeated tiles cost O(1) transitions, not O(count).
void blit_tex(VkCommandBuffer cmd, VkTexture &src, VkImage dst,
              const VkImageBlit *regions, uint32_t count, VkFilter filter) {
  if (count == 0)
    return;
  image_barrier(cmd, src.image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);

  for (uint32_t i = 0; i < count; ++i)
    vkCmdBlitImage(cmd, src.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &regions[i],
                   filter);

  image_barrier(cmd, src.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

// Spec 002 (DI-18): the observation's name of a stack layer kind.
const char *layer_kind_name(AytherLayerKind kind) {
  switch (kind) {
  case AytherLayerKind::VdpPlaneB:
    return "plane_b";
  case AytherLayerKind::VdpPlaneA:
    return "plane_a";
  case AytherLayerKind::VdpWindow:
    return "window";
  case AytherLayerKind::VdpSprites:
    return "sprites";
  case AytherLayerKind::TileSubs:
    return "tile_subs";
  case AytherLayerKind::Video:
    return "video";
  case AytherLayerKind::Picture:
    return "picture";
  case AytherLayerKind::Panorama:
    return "panorama";
  case AytherLayerKind::PlaneTilesLo:
    return "plane_tiles_lo";
  case AytherLayerKind::SpritesHd:
    return "sprites_hd";
  case AytherLayerKind::Mode3:
    return "entities";
  case AytherLayerKind::Anim:
    return "animations";
  case AytherLayerKind::VdpFrente:
    return "foreground";
  case AytherLayerKind::PlaneTilesHi:
    return "plane_tiles_hi";
  case AytherLayerKind::Custom:
    return "overlay";
  }
  return "overlay";
}

// Full source image → a destination rectangle.
VkImageBlit full_to_rect(uint32_t srcW, uint32_t srcH, int32_t dx, int32_t dy,
                         int32_t dw, int32_t dh) {
  VkImageBlit r{};
  r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.srcOffsets[0] = {0, 0, 0};
  r.srcOffsets[1] = {static_cast<int32_t>(srcW), static_cast<int32_t>(srcH), 1};
  r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.dstOffsets[0] = {dx, dy, 0};
  r.dstOffsets[1] = {dx + dw, dy + dh, 1};
  return r;
}

} // namespace

struct AytherRenderer::FrameScratch {
  struct TileItem {
    VkTexture *tex = nullptr;
    VkImageBlit region{};
  };

  std::vector<VkIndexedPlane::CellQuad> scene_quads;
  std::vector<uint8_t> plane_tile_tint;
  std::vector<uint8_t> plane_tile_alpha;
  std::vector<uint8_t> plane_focused;
  std::vector<uint8_t> sub_has_anchor;
  std::vector<uint8_t> sub_resident;
  std::vector<uint8_t> band_drop; // spec 002 (DI-17): subs touching a band
  std::vector<uint8_t> plane_resident;
  std::vector<int> plane_lo_layer;
  std::vector<AytherSpriteSub> lo_subs;
  std::vector<uint8_t> lo_flips, lo_tint, lo_alpha;
  std::vector<AytherSpriteSub> part_subs;
  std::vector<float> part_z;
  std::vector<uint8_t> part_flips, part_tint;
  std::vector<uint8_t> plane_hi_anchor;
  std::vector<uint8_t> plane_hi_drawn;
  std::vector<TileItem> tile_items;
  std::vector<VkImageBlit> tile_group;
  std::vector<AytherSpriteSub> overlay_strip;
  std::vector<uint8_t> overlay_alphas;
  std::vector<uint8_t> overlay_tint;
  // Spec 002 (DI-20): the band blits of a frame.
  std::vector<uint8_t> band_rows;
  std::vector<VkImageBlit> band_core_blits;
  std::vector<VkImageBlit> band_prev_blits;
};

class AytherRenderer::Impl {
public:
  static constexpr std::uint32_t kEmuW = 320;
  static constexpr std::uint32_t kEmuH = 240;

  RuntimeOptions options_;
  VkRenderTarget target_;
  VkRenderTarget compare_;
  VkCommandPool rb_pool_ = VK_NULL_HANDLE;
  VkCommandBuffer rb_cmd_ = VK_NULL_HANDLE;
  VkFence rb_fence_ = VK_NULL_HANDLE;
  VkBuffer rb_buf_ = VK_NULL_HANDLE;
  VmaAllocation rb_alloc_ = VK_NULL_HANDLE;
  void *rb_map_ = nullptr;
  VkTexture emu_tex_;
  std::uint32_t emu_w_ = 0;
  std::uint32_t emu_h_ = 0;
  TileTexCache tile_cache_;
  VkSprite sprite_;
  bool sprite_ok_ = false;
  // Spec 002 (R6, BR-092): decode a missing sprite texture before composing
  // the frame that needs it (deterministic) instead of in the background.
  bool sync_textures_ = true;
  VkIndexedPlane indexed_;
  bool indexed_ok_ = false;
  bool checker_ = false;
  int focus_layer_ = -1;
  std::unique_ptr<FrameScratch> scratch_ = std::make_unique<FrameScratch>();
  ayther::engine::VulkanContextView context_{};
  // Spec 002 (C3): draw report of the last render(), one row per sprite sub.
  std::vector<ayther::engine::render_observation::ReplacementDraw> draw_rows_;
  // Spec 002 (DI-18, C3 1.1): the stack's layers of the last render().
  std::vector<ayther::engine::render_observation::LayerView> layer_rows_;
  size_t layer_row_ = 0; // the layer being drawn
  std::uint64_t draw_frame_ = 0;
  bool draw_hd_ = true;
  // Spec 002 (DI-20): the previous composed frame and the core's image it
  // came from. A raster band of the next frame keeps this HD where the core
  // drew the same pixels. Optional: without it the bands are the core's.
  VkRenderTarget prev_target_;
  bool prev_target_ok_ = false;
  bool prev_valid_ = false; // holds frame `prev_frame_`, in TRANSFER_SRC
  std::uint64_t prev_frame_ = 0;
  std::vector<std::uint8_t> prev_fb_;
  std::int32_t prev_fb_w_ = 0;
  std::int32_t prev_fb_h_ = 0;
  std::int32_t prev_fb_bpp_ = 0;
  std::vector<std::uint8_t> prev_sprite_rows_;
};

namespace {
// RETRO_PIXEL_FORMAT_*: 0RGB1555 and RGB565 are 2 bytes, XRGB8888 is 4.
std::int32_t fb_bytes_per_pixel(int format) { return format == 1 ? 4 : 2; }

// Spec 002 (DI-20): the lines a sprite of the frame covers, original or
// replacement. The previous HD may hold a sprite where the core does not.
void mark_sprite_rows(const FrameView &fv, std::vector<std::uint8_t> &rows) {
  rows.assign(fv.fb_height > 0 ? static_cast<std::size_t>(fv.fb_height) : 0U,
              0);
  const auto mark = [&](int top, int height) {
    const int bottom = top + height;
    for (int y = (std::max)(top, 0);
         y < (std::min)(bottom, static_cast<int>(rows.size())); ++y)
      rows[static_cast<std::size_t>(y)] = 1;
  };
  for (uint32_t e = 0; fv.scene && e < fv.scene_count; ++e)
    if (fv.scene[e].layer == 3)
      mark(fv.scene[e].y, fv.scene[e].h);
  for (uint32_t s = 0; fv.sprite_subs && s < fv.sprite_sub_count; ++s) {
    const AytherSpriteSub &sub = fv.sprite_subs[s];
    mark(sub.screen_y, sub.h_px ? sub.h_px : sub.h_tiles * 8);
  }
}
} // namespace

AytherRenderer::AytherRenderer() : impl_(std::make_unique<Impl>()) {}
AytherRenderer::~AytherRenderer() {
  if (impl_->context_.is_valid())
    shutdown(impl_->context_);
}

bool AytherRenderer::is_ready() const { return impl_->target_.is_ready(); }

std::uint32_t AytherRenderer::emu_frame_w() const { return impl_->emu_w_; }

std::uint32_t AytherRenderer::emu_frame_h() const { return impl_->emu_h_; }

void AytherRenderer::set_checker(bool on) noexcept { impl_->checker_ = on; }

bool AytherRenderer::checker() const noexcept { return impl_->checker_; }

void AytherRenderer::set_focus_layer(int layer) noexcept {
  impl_->focus_layer_ = layer;
}

int AytherRenderer::focus_layer() const noexcept { return impl_->focus_layer_; }

VkImage AytherRenderer::framebuffer_image() const {
  return impl_->target_.image();
}

VkImageView AytherRenderer::framebuffer_view() const {
  return impl_->target_.view();
}

VkSampler AytherRenderer::framebuffer_sampler() const {
  return impl_->target_.sampler();
}

VkExtent2D AytherRenderer::framebuffer_extent() const {
  return impl_->target_.extent();
}

bool AytherRenderer::compare_ready() const {
  return impl_->compare_.is_ready();
}

VkImage AytherRenderer::compare_image() const {
  return impl_->compare_.image();
}

VkImageView AytherRenderer::compare_view() const {
  return impl_->compare_.view();
}

VkSampler AytherRenderer::compare_sampler() const {
  return impl_->compare_.sampler();
}

VkExtent2D AytherRenderer::compare_extent() const {
  return impl_->compare_.extent();
}

namespace {

ayther::engine::RenderImageView
render_image_view(const VkRenderTarget &target,
                  const ayther::engine::VulkanContextView &context) noexcept {
  if (!target.is_ready() || !context.is_valid()) {
    return {};
  }

  return {
      .image = target.image(),
      .image_view = target.view(),
      .sampler = target.sampler(),
      .format = target.format(),
      .extent = target.extent(),
      .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      .ready_stage_mask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
      .ready_access_mask = VK_ACCESS_SHADER_READ_BIT,
      .queue_family_index = context.graphics_family(),
  };
}

} // namespace

ayther::engine::RenderImageView AytherRenderer::render_image() const noexcept {
  return render_image_view(impl_->target_, impl_->context_);
}

ayther::engine::RenderImageView
AytherRenderer::compare_render_image() const noexcept {
  return render_image_view(impl_->compare_, impl_->context_);
}

bool AytherRenderer::init(const ayther::engine::VulkanContextView &ctx,
                          uint32_t canvas_w, uint32_t canvas_h,
                          const char *shader_dir) {
  impl_->options_ = RuntimeOptions::process();
  impl_->context_ = ctx;
  if (!impl_->context_.is_valid()) {
    return false;
  }
  if (!impl_->emu_tex_.init(impl_->context_, Impl::kEmuW, Impl::kEmuH)) {
    ayther::log::write(ayther::log::Severity::Error, "renderer",
                       "emu_texture_init_failed", "emu texture init failed");
    return false;
  }
  if (!impl_->target_.init(impl_->context_, canvas_w, canvas_h)) {
    ayther::log::write(ayther::log::Severity::Error, "renderer",
                       "offscreen_target_init_failed",
                       "offscreen target init failed");
    return false;
  }
  impl_->prev_target_ok_ =
      impl_->prev_target_.init(impl_->context_, canvas_w, canvas_h);
  impl_->prev_valid_ = false;
  if (!impl_->prev_target_ok_)
    ayther::log::write(ayther::log::Severity::Warning, "renderer",
                       "band_carry_disabled",
                       "previous-frame target unavailable: raster bands "
                       "show the core's image");

  // HD sprite overlay — renders into the offscreen target. Optional: if the
  // SPIR-V shaders are missing, sprites are skipped (emu+tiles still render).
  const std::filesystem::path dir = shader_dir != nullptr
                                        ? std::filesystem::path{shader_dir}
                                        : std::filesystem::path{};
  const std::string sprite_vert = (dir / "sprite.vert.spv").string();
  const std::string sprite_frag = (dir / "sprite.frag.spv").string();
  impl_->sprite_ok_ = impl_->sprite_.init(
      impl_->context_, impl_->target_.format(), canvas_w, canvas_h,
      impl_->target_.view(), sprite_vert.c_str(), sprite_frag.c_str(),
      impl_->target_.depth_view()); // spec 002 R3: the sprite layer depth
  if (!impl_->sprite_ok_)
    ayther::log::write(ayther::log::Severity::Warning, "renderer",
                       "sprite_overlay_disabled_shaders",
                       "sprite overlay disabled (no shaders)");

  // R-5 (): pipeline indexado del compose sin blit. Opcional como el de
  // sprites: sin shaders, el camino de escena cae al blit del emulador.
  const std::string indexed_vert = (dir / "indexed_plane.vert.spv").string();
  const std::string indexed_frag = (dir / "indexed_plane.frag.spv").string();
  impl_->indexed_ok_ =
      impl_->indexed_.init(impl_->context_, impl_->target_,
                           indexed_vert.c_str(), indexed_frag.c_str());
  if (!impl_->indexed_ok_)
    ayther::log::write(ayther::log::Severity::Warning, "renderer",
                       "scene_compose_disabled_shaders",
                       "scene compose disabled (no shaders)");
  return true;
}

bool AytherRenderer::resize(const ayther::engine::VulkanContextView &ctx,
                            uint32_t canvas_w, uint32_t canvas_h) {
  if (!impl_->target_.resize(ctx, canvas_w, canvas_h))
    return false;
  impl_->prev_valid_ = false;
  if (impl_->prev_target_ok_)
    impl_->prev_target_ok_ =
        impl_->prev_target_.resize(ctx, canvas_w, canvas_h);
  if (impl_->sprite_ok_) // the offscreen view changed — rebuild the sprite
                         // framebuffer
    impl_->sprite_.rebuild(ctx, canvas_w, canvas_h, impl_->target_.view(),
                           impl_->target_.depth_view());
  if (impl_->indexed_ok_) // ídem para el framebuffer del compose indexado (R-5)
    impl_->indexed_ok_ = impl_->indexed_.rebuild(ctx, impl_->target_);
  return true;
}

void AytherRenderer::evict_pack_textures(
    const ayther::engine::VulkanContextView &ctx) {
  impl_->tile_cache_.shutdown(ctx);
  if (impl_->sprite_ok_)
    impl_->sprite_.clear_textures(ctx);
}

void AytherRenderer::evict_sprite_texture(
    const ayther::engine::VulkanContextView &ctx, const std::string &path) {
  if (impl_->sprite_ok_)
    impl_->sprite_.evict(ctx, path);
}

void AytherRenderer::poll_disk_sprite_textures(
    const ayther::engine::VulkanContextView &ctx) {
  // Hot-reload de autoría: assets de DISCO reescritos/aparecidos → evict
  // (la recarga la dispara el próximo draw). Ver VkSprite::poll_disk.
  if (impl_->sprite_ok_)
    impl_->sprite_.poll_disk(ctx);
}

void AytherRenderer::prewarm_sprite(const std::string &path, uint8_t flip) {
  //  fase 2: decode asincrono anticipado de un asset SUELTO de disco —
  // al alimentar poses, no en su primera aparicion (pico > frame budget →
  // crackle de audio). El upload lo hace pump_uploads en el proximo draw.
  if (impl_->sprite_ok_)
    impl_->sprite_.prewarm(path, nullptr, flip);
}

AytherRenderer::PrewarmReport AytherRenderer::prewarm_textures(
    const ayther::engine::VulkanContextView &ctx, ayther::engine::PackView pack,
    const std::vector<std::string> &assets, std::uint64_t budget_bytes) {
  // Spec 002 (R6, BR-091): one transient command buffer of its own, so the
  // preparation does not depend on readback_init; the queue is idle here.
  PrewarmReport report;
  report.assets = static_cast<std::uint32_t>(assets.size());
  if (!impl_->sprite_ok_ || assets.empty())
    return report;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkCommandPoolCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  pi.queueFamilyIndex = ctx.graphics_family();
  VkCommandBufferAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkFenceCreateInfo fi{};
  fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  const auto release = [&] {
    if (fence != VK_NULL_HANDLE)
      vkDestroyFence(ctx.device(), fence, nullptr);
    if (pool != VK_NULL_HANDLE)
      vkDestroyCommandPool(ctx.device(), pool, nullptr);
  };
  if (vkCreateCommandPool(ctx.device(), &pi, nullptr, &pool) != VK_SUCCESS)
    return report;
  ai.commandPool = pool;
  if (vkAllocateCommandBuffers(ctx.device(), &ai, &cmd) != VK_SUCCESS ||
      vkCreateFence(ctx.device(), &fi, nullptr, &fence) != VK_SUCCESS ||
      vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) {
    release();
    return report;
  }
  const VkSprite::PreloadStats stats = impl_->sprite_.preload(
      ctx, cmd, static_cast<AyArchive *>(pack.handle_), assets, budget_bytes);
  vkEndCommandBuffer(cmd);
  const auto t0 = std::chrono::steady_clock::now();
  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  if (vkQueueSubmit(ctx.graphics_queue(), 1, &si, fence) == VK_SUCCESS)
    vkWaitForFences(ctx.device(), 1, &fence, VK_TRUE, UINT64_MAX);
  report.upload_ms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
  release();
  report.resident = stats.resident;
  report.over_budget = stats.over_budget;
  report.failed = stats.failed;
  report.missing_assets = stats.failed_paths;
  report.gpu_bytes = stats.gpu_bytes;
  report.decode_ms = stats.decode_ms;
  return report;
}

void AytherRenderer::set_synchronous_textures(bool on) noexcept {
  impl_->sync_textures_ = on;
}

AytherRenderer::TextureState
AytherRenderer::sprite_texture_state(const std::string &path) const {
  if (!impl_->sprite_ok_)
    return TextureState::not_requested;
  switch (impl_->sprite_.texture_state(path)) {
  case VkSprite::TexState::Pending:
    return TextureState::pending;
  case VkSprite::TexState::Ready:
    return TextureState::ready;
  case VkSprite::TexState::Failed:
    return TextureState::failed;
  case VkSprite::TexState::NotRequested:
    break;
  }
  return TextureState::not_requested;
}

void AytherRenderer::prewarm_sprite_mask(const std::string &path,
                                         uint8_t flip) {
  // Vestuario: la máscara paga el mismo pico de decode que el asset.
  if (impl_->sprite_ok_)
    impl_->sprite_.prewarm(path, nullptr, flip, /*mask=*/true);
}

void AytherRenderer::shutdown(const ayther::engine::VulkanContextView &ctx) {
  const auto &active_context =
      impl_->context_.is_valid() ? impl_->context_ : ctx;
  readback_shutdown(active_context);
  impl_->indexed_.shutdown(active_context);
  impl_->sprite_.shutdown(active_context);
  impl_->tile_cache_.shutdown(active_context);
  impl_->emu_tex_.shutdown(active_context);
  impl_->compare_.shutdown(active_context); //  (no-op si el A/B nunca se abrió)
  impl_->target_.shutdown(active_context);
  impl_->prev_target_.shutdown(active_context);
  impl_->prev_target_ok_ = false;
  impl_->prev_valid_ = false;
  impl_->context_ = {};
}

// R-8 (): estado de carga del asset del SUB de un elemento — la clave
// (path + flip) replica EXACTAMENTE la que usan las lanes al dibujar, así el
// checker y el reporte de cobertura miran la misma entrada del cache.
AytherRenderer::TextureState
AytherRenderer::sub_texture_state(const FrameView &fv,
                                  const SceneElement &e) const {
  const char *path = nullptr;
  uint8_t flip = 0;
  if (e.sub >= 0) {
    if (e.sub_kind == 1 && (uint32_t)e.sub < fv.sprite_sub_count) {
      path = fv.sprite_subs[e.sub].asset_path;
      flip =
          fv.sprite_sub_flips ? (uint8_t)(fv.sprite_sub_flips[e.sub] & 3) : 0;
    } else if (e.sub_kind == 2 && (uint32_t)e.sub < fv.plane_tile_sub_count) {
      path = fv.plane_tile_subs[e.sub].asset_path;
      flip =
          fv.plane_tile_flips ? (uint8_t)(fv.plane_tile_flips[e.sub] & 3) : 0;
    }
  }
  if (!path || !path[0])
    return TextureState::not_requested;
  switch (impl_->sprite_.texture_state(path, flip)) {
  case VkSprite::TexState::NotRequested:
    return TextureState::not_requested;
  case VkSprite::TexState::Pending:
    return TextureState::pending;
  case VkSprite::TexState::Ready:
    return TextureState::ready;
  case VkSprite::TexState::Failed:
    return TextureState::failed;
  }
  return TextureState::failed;
}

ayther::engine::render_observation::DrawReport
AytherRenderer::last_draw_report() const noexcept {
  ayther::engine::render_observation::DrawReport report;
  report.emulation_frame = impl_->draw_frame_;
  report.hd_enabled = impl_->draw_hd_;
  report.replacements = impl_->draw_rows_;
  report.layers = impl_->layer_rows_;
  return report;
}

void AytherRenderer::render(const ayther::engine::VulkanContextView &ctx,
                            VkCommandBuffer cmd, const FrameView &fv,
                            ayther::engine::PackView pack_view, bool hd_on,
                            const AytherLayerStack *layers, uint8_t vdp_mask) {
  namespace ro = ayther::engine::render_observation;
  // Spec 002 (C3): the draw report of this frame. Rows start as discarded
  // and each sprite-sub draw below marks how it was drawn; the texture
  // state is read once the frame is recorded.
  impl_->draw_frame_ = fv.frame_index;
  impl_->draw_hd_ = hd_on;
  // Spec 002 (R8, RF-10.3): a frame with raster writes in mid-screen cannot
  // be composed element by element: it is presented with the originals only
  // (the core's image), never an original and its replacement together. The
  // report keeps HD on, so each replacement reads as discarded and the
  // observation gives frame_not_composable. Spec 002 (A): so is a frame with
  // the display off, which shows the backdrop only.
  if (session::frame_requires_core_image(fv.scene_dirty))
    hd_on = false;
  impl_->draw_rows_.clear();
  impl_->layer_rows_.clear();
  if (!impl_->target_.is_ready())
    return;
  impl_->draw_rows_.assign(fv.sprite_subs ? fv.sprite_sub_count : 0u,
                           ro::ReplacementDraw{ro::DrawOutcome::discarded,
                                               ro::TextureState::pending});
  auto mark_sprite_draw = [&](uint32_t si, ro::DrawOutcome outcome) {
    if (si < impl_->draw_rows_.size())
      impl_->draw_rows_[si].draw = outcome;
  };
  auto *pack = static_cast<AyArchive *>(pack_view.handle_);

  // R-4 (): sin stack del caller, el por defecto — misma lista y mismo
  // orden que las lanes cableadas históricas (los smokes no cambian).
  static const AytherLayerStack kDefaultLayers;
  const AytherLayerStack &stack = layers ? *layers : kDefaultLayers;

  // 1. Upload the emulator software framebuffer (skip on a duplicate frame —
  //    impl_->emu_tex_ keeps the previous content, still in SHADER_READ_ONLY).
  if (fv.fb_pixels) {
    impl_->emu_tex_.upload(ctx, cmd, fv.fb_pixels, fv.fb_width, fv.fb_height,
                           fv.fb_pitch,
                           static_cast<TexPixelFormat::Value>(fv.fb_format));
    // El fb del core cambia de modo (256/320 x 192/224/240) y impl_->emu_tex_
    // se crea al maximo: blitear las dims del FRAME, no las de la textura, o el
    // canvas arrastra una franja muerta abajo/derecha.
    impl_->emu_w_ = fv.fb_width ? fv.fb_width : impl_->emu_w_;
    impl_->emu_h_ = fv.fb_height ? fv.fb_height : impl_->emu_h_;
  }

  const VkExtent2D canvas = impl_->target_.extent();

  // 2. Offscreen UNDEFINED -> TRANSFER_DST (every blit writes here).
  image_barrier(cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);

  //  fase 2: subir al GPU los decodes de textura terminados (worker
  // asincrono de VkSprite) — 1 vez por frame, ANTES de los pases que las
  // consumen, y aunque este frame no haya subs (el prewarm progresa igual).
  //
  // EL TOPE Y SU HISTORIA. Se fijó en 1 creyendo que un upload costaba ~3,5 ms
  // y que 2 por frame drenarían el backlog de audio.  mostró que el 92%
  // de esos 3,5 ms era un fprintf contra la consola: el costo real es 0,44 ms
  // de media (0,077 fijo + 0,375 de memcpy), o sea diez veces menos. Con eso
  // la justificación original ya no se sostiene.
  //
  // MEDIDO (), reproduciendo Demo Amazona a ritmo real, 128 uploads y
  // ~403 MB en cada corrida:
  //
  //     tope   media    max     starved   frames >20 ms
  //       1    0,63 ms  2,64       0           11
  //       2    0,51 ms  4,06       0           10
  //       4    0,36 ms  1,52       0           52
  //
  // El AUDIO aguanta los tres (starved 0), así que el límite no es el mixer:
  // es la FLUIDEZ. Con 4 los frames lentos se quintuplican, y el probe sólo
  // muestrea 1 vez cada 500 ms — 52 sobre ~80 ventanas posibles es sostenido,
  // no una ráfaga. Con 2 el costo no se distingue del de 1 y los assets
  // drenan al doble de velocidad: menos pop-in por el mismo precio.
  //
  // De ahí el default 2. El env var se queda como escape y para repetir la
  // medición sin recompilar.
  //
  // Y NO se le aplica al VIDEO (): una textura persistente que se re-sube
  // cada frame no crea imagen, ni mips, ni descriptores — no pasa por acá.
  if (impl_->sprite_ok_) {
    constexpr auto kMaxUploadBudget =
        static_cast<std::uint32_t>(std::numeric_limits<int>::max());
    const auto upload_budget = static_cast<int>(
        std::min(impl_->options_.upload_budget(), kMaxUploadBudget));
    impl_->sprite_.pump_uploads(ctx, cmd, upload_budget);
  }
  // : liberar el staging de tiles ya garantizados por fence (1×/frame).
  impl_->tile_cache_.pump(ctx);

  // R-4 (): las lanes se despachan desde el STACK DE CAPAS, en su orden.
  // Cada cuerpo es la lane histórica intacta (comentarios incluidos); lo que
  // antes era el orden textual de los ifs ahora es la posición en la lista.
  // Las 4 capas VDP del prefijo disparan el blit del emulador UNA vez (su
  // visibilidad individual viaja por la máscara de sesión, no por acá); una
  // capa oculta se saltea; una Custom no dibuja nada todavía (R-7).
  bool emu_blitted = false;

  // R-5: estado compartido de los DOS pases de escena (base pri-0 en el
  // prefijo VDP; primer plano pri-1 en VdpFrente, sobre las lanes HD).
  const bool scene_ready = fv.scene && fv.scene_count && fv.scene_vram &&
                           fv.scene_cram && !fv.scene_dirty &&
                           impl_->indexed_ok_ && impl_->emu_w_ && impl_->emu_h_;
  bool scene_composed = false; // el pase base corrió → VdpFrente dibuja
  bool scene_vis[4] = {true, true, true, true}; // B, A, W, Sprites
  bool pano_lane_vis = true; // ojo de la lane Panorámica (gate del inline)
  bool spr_lane_visible =
      true; // ojo de Sprites HD (gate de los pri-1 diferidos)
  for (const AytherLayer &vl : stack.layers()) {
    switch (vl.kind) {
    case AytherLayerKind::VdpPlaneB:
      scene_vis[0] = vl.visible;
      break;
    case AytherLayerKind::VdpPlaneA:
      scene_vis[1] = vl.visible;
      break;
    case AytherLayerKind::VdpWindow:
      scene_vis[2] = vl.visible;
      break;
    case AytherLayerKind::VdpSprites:
      scene_vis[3] = vl.visible;
      break;
    case AytherLayerKind::Panorama:
      pano_lane_vis = vl.visible;
      break;
    case AytherLayerKind::SpritesHd:
      spr_lane_visible = vl.visible;
      break;
    default:
      break;
    }
  }
  // Ojos de workspace (ex canal 0x102): AND con el stack, por elemento.
  scene_vis[0] = scene_vis[0] && (vdp_mask & 0x02); // B
  scene_vis[1] = scene_vis[1] && (vdp_mask & 0x01); // A
  scene_vis[2] = scene_vis[2] && (vdp_mask & 0x04); // Window
  scene_vis[3] = scene_vis[3] && (vdp_mask & 0x08); // Sprites
  //  fase 0: el ancho LÓGICO manda sobre el nativo. Con `wide_w` el
  // frame del emulador se centra y a los lados queda el área extendida; sin
  // él, `logical_w == impl_->emu_w_` y todo sale exactamente como siempre.
  const uint32_t logical_w =
      fv.wide_w > impl_->emu_w_ ? fv.wide_w : impl_->emu_w_;
  const float scene_sx =
      logical_w ? (float)canvas.width / (float)logical_w : 1.f;
  // Desplazamiento de CENTRADO, en píxeles del canvas. Es lo único que hay
  // que sumar a cada x: el resto del pipeline ya trabaja en espacio emu.
  const float wide_dx = 0.5f * (float)(logical_w - impl_->emu_w_) * scene_sx;
  // El mismo corrimiento en espacio EMU, para los quads de sprite: sus subs
  // vienen en coordenadas nativas y el pase los escala por su cuenta.
  const float wide_dx_emu = 0.5f * (float)(logical_w - impl_->emu_w_);
  impl_->sprite_.set_wide_offset(wide_dx_emu);
  const float scene_sy =
      impl_->emu_h_ ? (float)canvas.height / (float)impl_->emu_h_ : 1.f;
  const int32_t scene_scissor =
      fv.scene_left_blank ? (int32_t)(8.f * scene_sx + 0.5f) : 0;
  auto &scene_quads = impl_->scratch_->scene_quads;
  // Subs de sprite ANCLADOS a un elemento de la escena: los despacha el pase
  // de escena, en el z de la cadena. Se marca por la sola EXISTENCIA del ancla
  // en el inventario — no por haber dibujado. Esa distinción es la que hace que
  // ocultar apague de verdad el HD (2026-07-31): si el ancla se saltea (ojo del
  // Inspector, o su capa apagada desde el header del timeline), marcarlo sólo
  // al dibujar dejaba el sub en 0 y la lane 4S lo re-dibujaba como si fuera un
  // sub SIN ancla — la pose con asset seguía viéndose. La lane 4S queda para su
  // propósito real: los subs sin ancla (slot 255 / entity-like).
  // Capa ENFOCADA () en las lanes HD. Las lanes no llevan capa propia —
  // REEMPLAZAN contenido de una — así que el atenuado se decide por la capa a
  // la que sustituyen: Sprites/Modo 3/Anim son de la capa Sprites; Cuadro,
  // Panorámica, tiles de plano y video son del FONDO. Sin esto la capa
  // enfocada sólo se notaría en lo que NO tiene asset, o sea al revés.
  // Los tiles de plano sí se resuelven celda por celda más abajo (el sub sabe
  // su elemento, y el elemento su capa); el Cuadro cubre el 100% de la
  // pantalla y no distingue A de B por construcción.
  // El atenuado son DOS cosas: oscurecer a 0.25 y componer al 75% de opacidad.
  // La opacidad no es decorativa — oscurecer solo deja el HD igual de OPACO, y
  // una capa de fondo atenuada seguía tapando por completo a la enfocada que
  // tiene detrás (el caso normal al autorar el Plano B con un Cuadro delante).
  // Plane focus leaves more context visible because planes can be sparse.
  const float unfocused_brightness = impl_->focus_layer_ == 3 ? 0.25f : 0.5f;
  constexpr float kUnfocusedOpacity = 0.75f;
  const auto unfocused_tint =
      static_cast<uint32_t>(std::lround(unfocused_brightness * 64.0f));
  const uint32_t unfocused_rgb =
      unfocused_tint | (unfocused_tint << 8) | (unfocused_tint << 16);
  const bool focusing = impl_->focus_layer_ >= 0;
  const float dim_spr =
      focusing && impl_->focus_layer_ != 3 ? unfocused_brightness : 1.0f;
  const float dim_bg =
      focusing && impl_->focus_layer_ > 1 ? unfocused_brightness : 1.0f;
  const float op_spr = dim_spr < 1.0f ? kUnfocusedOpacity : 1.0f;
  const float op_bg = dim_bg < 1.0f ? kUnfocusedOpacity : 1.0f;
  // Tiles de plano: el sub SÍ sabe su capa (por el elemento que lo reclama),
  // así que A y B se distinguen. Una sola llamada mezcla capas, así que el
  // atenuado va POR SUB — tinte Q2.6 (64 = 1.0, 16 = 0.25) y opacidad 0-255.
  auto &plane_tile_tint = impl_->scratch_->plane_tile_tint;
  auto &plane_tile_alpha = impl_->scratch_->plane_tile_alpha;
  plane_tile_tint.clear();
  plane_tile_alpha.clear();
  // Tinte E1 de la sesión (quads de SET con referencia autorada — el Objeto
  // sigue los fundidos de paleta): base del vector, sobre TODO el rango
  // [0,count) porque la lane HI y el pase inline también lo consumen.
  if (fv.plane_tile_sub_tint && fv.plane_tile_sub_count > 0)
    plane_tile_tint.assign(fv.plane_tile_sub_tint,
                           fv.plane_tile_sub_tint +
                               (size_t)fv.plane_tile_sub_count * 3);
  if (focusing && fv.plane_tile_sub_hi > 0) {
    if (plane_tile_tint.empty())
      plane_tile_tint.assign((size_t)fv.plane_tile_sub_count * 3, 64);
    plane_tile_alpha.assign((size_t)fv.plane_tile_sub_hi,
                            (uint8_t)(255 * kUnfocusedOpacity));
    auto &plane_focused = impl_->scratch_->plane_focused;
    plane_focused.assign(fv.plane_tile_sub_hi, 0);
    if (scene_ready)
      for (uint32_t i = 0; i < fv.scene_count; ++i) {
        const SceneElement &e = fv.scene[i];
        if (e.sub_kind == 2 && e.sub >= 0 &&
            (uint32_t)e.sub < fv.plane_tile_sub_hi &&
            (int)e.layer == impl_->focus_layer_)
          plane_focused[e.sub] = 1;
      }
    // Multiply the authored palette tint by the focus brightness;
    // the focused layer retains its authored tint unchanged.
    for (uint32_t s = 0; s < fv.plane_tile_sub_hi; ++s) {
      if (plane_focused[s]) {
        plane_tile_alpha[s] = 255;
        continue;
      }
      for (int c = 0; c < 3; ++c) {
        uint8_t &v = plane_tile_tint[(size_t)s * 3 + c];
        v = (uint8_t)(((uint32_t)v * unfocused_tint) >> 6);
      }
    }
  }

  auto &sub_has_anchor = impl_->scratch_->sub_has_anchor;
  sub_has_anchor.assign(fv.sprite_sub_count, 0);
  // Spec 002 (R6, RF-9.1/RF-9.2): a sprite sub hides the originals it claims
  // only while its texture is resident (session/texture_residency.h). One
  // that is not is asked for here, so its decode is under way even when no
  // anchor draws it; until it lands, its anchor and members keep their
  // originals and no frame loses the element.
  // A plane tile sub (a cell or a set) follows the same rule (BR-092: the
  // letters of the Golden Axe menu are cells of a set).
  const auto resident_now = [&](const char *path, uint8_t flip) -> uint8_t {
    if (!path[0])
      return 1;
    session::Residency residency = session::Residency::not_requested;
    switch (impl_->sprite_.texture_state(path, flip)) {
    case VkSprite::TexState::Ready:
      residency = session::Residency::ready;
      break;
    case VkSprite::TexState::Pending:
      residency = session::Residency::pending;
      break;
    case VkSprite::TexState::Failed:
      residency = session::Residency::failed;
      break;
    case VkSprite::TexState::NotRequested:
      if (!impl_->sync_textures_)
        impl_->sprite_.prewarm(path, pack, flip);
      break;
    }
    // Spec 002 (R6, BR-092): deterministic residency — what this frame needs
    // is decoded and uploaded now, before the frame is composed.
    if (impl_->sync_textures_ &&
        (residency == session::Residency::not_requested ||
         residency == session::Residency::pending))
      residency = impl_->sprite_.make_resident(ctx, cmd, path, pack)
                      ? session::Residency::ready
                      : session::Residency::failed;
    return session::claimed_draw(residency) == session::ClaimedDraw::replacement
               ? 1
               : 0;
  };
  auto &sub_resident = impl_->scratch_->sub_resident;
  sub_resident.assign(fv.sprite_sub_count, 1);
  if (hd_on && fv.sprite_subs)
    for (uint32_t s = 0; s < fv.sprite_sub_count; ++s) {
      sub_resident[s] = resident_now(
          fv.sprite_subs[s].asset_path,
          fv.sprite_sub_flips ? (uint8_t)(fv.sprite_sub_flips[s] & 3) : 0);
      // Spec 018: the zones are part of the look. While they load the original
      // stays, rather than a flash of the image in another colour; if they
      // cannot be read, the image is drawn with its own colours (RF-4).
      const char *zones = fv.sprite_subs[s].zones_path;
      if (zones[0] && !resident_now(zones, 0) &&
          impl_->sprite_.texture_state(zones) != VkSprite::TexState::Failed)
        sub_resident[s] = 0;
    }
  // Spec 002 (DI-17, RF-10.1): a sprite replacement that touches a raster
  // band is not applied this frame. Its members are drawn as originals, in
  // and out of the band, so the element never shows as original and as
  // replacement at once.
  // Spec 002 (DI-22): with HD, a band caused only by pattern writes (text,
  // tiles written in mid-screen) is composed from the frame's final state,
  // like the rest of the frame: those patterns show at most one frame early.
  // Without any HD the band stays the core's image, so O1 is unchanged.
  constexpr uint32_t kPatternReasons =
      session::kRasterReasonVram | session::kRasterReasonDma;
  const bool hd_present = pack != nullptr ||
                          (fv.plane_tile_subs && fv.plane_tile_sub_count > 0) ||
                          (fv.sprite_subs && fv.sprite_sub_count > 0);
  const bool compose_bands =
      hd_on && hd_present && fv.raster_band_count > 0 &&
      (fv.raster_reasons & session::kRasterReasonVram) != 0 &&
      (fv.raster_reasons & ~kPatternReasons) == 0;
  auto &band_drop = impl_->scratch_->band_drop;
  band_drop.assign(fv.sprite_sub_count, 0);
  if (fv.raster_band_count > 0 && fv.sprite_subs && !compose_bands) {
    const uint32_t bands = (std::min)(uint32_t{fv.raster_band_count}, 16U);
    const auto touches = [&](int top, int bottom) {
      for (uint32_t k = 0; k < bands; ++k)
        if (top < fv.raster_bands[k][1] && fv.raster_bands[k][0] < bottom)
          return true;
      return false;
    };
    for (uint32_t s2 = 0; s2 < fv.sprite_sub_count; ++s2) {
      const AytherSpriteSub &sub = fv.sprite_subs[s2];
      const int h = sub.h_px ? sub.h_px : sub.h_tiles * 8;
      band_drop[s2] = touches(sub.screen_y, sub.screen_y + h) ? 1 : 0;
    }
    for (uint32_t e2 = 0; fv.scene && e2 < fv.scene_count; ++e2) {
      const SceneElement &el = fv.scene[e2];
      const int32_t owner =
          el.owner >= 0 ? el.owner : (el.sub_kind == 1 ? el.sub : -1);
      if (el.layer == 3 && owner >= 0 &&
          (uint32_t)owner < fv.sprite_sub_count && touches(el.y, el.y + el.h))
        band_drop[owner] = 1;
    }
  }
  auto &plane_resident = impl_->scratch_->plane_resident;
  plane_resident.assign(fv.plane_tile_sub_count, 1);
  if (hd_on && fv.plane_tile_subs)
    for (uint32_t s = 0; s < fv.plane_tile_sub_count; ++s)
      plane_resident[s] = resident_now(
          fv.plane_tile_subs[s].asset_path,
          fv.plane_tile_flips ? (uint8_t)(fv.plane_tile_flips[s] & 3) : 0);
  // BR-092: every other textured replacement of the frame — panorama strip,
  // screen (Picture), entity and animation sheet — is made resident before
  // composing too, so no first appearance depends on decode timing (Golden
  // Axe frame 4788 lost its whole HD background, a panorama, while it
  // decoded). They claim nothing, so only their residency matters here.
  if (hd_on && impl_->sync_textures_) {
    const auto warm = [&](const AytherSpriteSub *subs, uint32_t n) {
      for (uint32_t s = 0; subs && s < n; ++s)
        (void)resident_now(subs[s].asset_path, 0);
    };
    warm(fv.panorama_subs, fv.panorama_sub_count);
    warm(fv.screen_subs, fv.screen_sub_count);
    warm(fv.entity_subs, fv.entity_sub_count);
    for (uint32_t a = 0; fv.anim_frames && a < fv.anim_frame_count; ++a)
      (void)resident_now(fv.anim_frames[a].asset, 0);
  }
  // Los subs de plano de ALTA prioridad con elemento en la escena se dibujan
  // INLINE en el pase pri-1 (z real de la cadena: un sprite pri-1 HD queda
  // DELANTE — las letras del título de GA sobre el isologotipo); la lane
  // PlaneTilesHi los saltea para no re-dibujarlos encima (mismo patrón que
  // la Panorámica: la lane queda como fallback del híbrido).
  auto &plane_hi_anchor = impl_->scratch_->plane_hi_anchor;
  plane_hi_anchor.assign(fv.plane_tile_sub_count, 0);
  // Un quad de SET (Objeto) es el sub de CIENTOS de elementos (el
  // isologotipo: 277 celdas) — se dibuja UNA vez, en el z del primero.
  auto &plane_hi_drawn = impl_->scratch_->plane_hi_drawn;
  plane_hi_drawn.assign(fv.plane_tile_sub_count, 0);
  if (scene_ready)
    for (uint32_t i = 0; i < fv.scene_count; ++i) {
      const SceneElement &e = fv.scene[i];
      if (e.layer == 3 && e.sub_kind == 1 && e.sub >= 0 &&
          (uint32_t)e.sub < fv.sprite_sub_count)
        sub_has_anchor[e.sub] = 1;
      if (e.layer < 3 && e.sub_kind == 2 &&
          e.sub >= (int32_t)fv.plane_tile_sub_hi &&
          (uint32_t)e.sub < fv.plane_tile_sub_count)
        plane_hi_anchor[e.sub] = 1;
    }
  // Dibuja un PASE de escena con los subs HD de sprites INLINE en su
  // posición del orden (la del ancla en la cadena): así una occ ajena
  // DELANTE de una pose HD queda delante (el caso de la amazona sobre el
  // dragón, que antes restauraba el compose 4C muerto). R-7: `want_layer`
  // filtra a UNA capa VDP (>=0) — cada capa del stack dibuja su pase en SU
  // posición, y una Custom intercalada queda de verdad entre ellas; -1 =
  // todas (el pase pri-1 de VdpFrente). Convención de layouts: el offscreen
  // entra y sale en TRANSFER_DST; cada flush de quads hace su barrera.
  //  v2: mapa (capa, x, y) → celda de PLANO del inventario, para que el
  // EPX de una celda mejorada vea a sus vecinas de la misma capa (y paleta:
  // índices de otra línea no son comparables). Se arma UNA vez por frame y
  // sólo si hay algo que mejorar — el camino sin enhance no paga nada.
  struct PlaneCellRef {
    uint16_t pattern;
    uint8_t flips, palette;
  };
  std::unordered_map<uint64_t, PlaneCellRef> plane_cells_by_pos;
  bool plane_cells_indexed = false;
  auto plane_key = [](uint8_t layer, int x, int y) -> uint64_t {
    return ((uint64_t)layer << 48) | ((uint64_t)(uint32_t)(x + 0x8000) << 16) |
           (uint64_t)(uint32_t)(y + 0x8000);
  };
  auto index_plane_cells = [&]() {
    if (plane_cells_indexed)
      return;
    plane_cells_indexed = true;
    for (uint32_t i = 0; i < fv.scene_count; ++i) {
      const SceneElement &c = fv.scene[i];
      if (c.layer > 2 || c.hidden)
        continue;
      plane_cells_by_pos.emplace(plane_key(c.layer, c.x, c.y),
                                 PlaneCellRef{c.pattern, c.flips, c.palette});
    }
  };
  auto plane_neighbor = [&](const SceneElement &e, int dx, int dy) -> uint32_t {
    auto it = plane_cells_by_pos.find(plane_key(e.layer, e.x + dx, e.y + dy));
    if (it == plane_cells_by_pos.end() || it->second.palette != e.palette)
      return 0u;
    return VkIndexedPlane::CellQuad::neighbor(it->second.pattern,
                                              it->second.flips);
  };
  // : lo mismo para SPRITES mejorados que se tocan (las letras del logo
  // son 4 sprites): mapa (x, y) → tile de cualquier sprite con fx_enhance,
  // expandido tile a tile con el mismo modelo column-major del emit. Se usa
  // cuando el vecino cae FUERA del propio metasprite; exige misma paleta y
  // misma prioridad (mismo pase de dibujo). Lazy y sólo con enhance.
  struct SpriteTileRef {
    uint16_t pattern;
    uint8_t flips, palette, priority;
  };
  std::unordered_map<uint64_t, SpriteTileRef> sprite_tiles_by_pos;
  bool sprite_tiles_indexed = false;
  auto index_sprite_tiles = [&]() {
    if (sprite_tiles_indexed)
      return;
    sprite_tiles_indexed = true;
    for (uint32_t i = 0; i < fv.scene_count; ++i) {
      const SceneElement &s = fv.scene[i];
      if (s.layer != 3 || !s.fx_enhance || s.hidden || s.claimed)
        continue;
      const int wt = s.w / 8, ht = s.h / 8;
      for (int col = 0; col < wt; ++col)
        for (int row = 0; row < ht; ++row) {
          const int dc = (s.flips & 1) ? wt - 1 - col : col;
          const int dr = (s.flips & 2) ? ht - 1 - row : row;
          sprite_tiles_by_pos.emplace(
              plane_key(3, s.x + dc * 8, s.y + dr * 8),
              SpriteTileRef{(uint16_t)((s.pattern + col * ht + row) & 0x7FF),
                            s.flips, s.palette, s.priority});
        }
    }
  };
  auto sprite_neighbor = [&](const SceneElement &e, int x, int y) -> uint32_t {
    index_sprite_tiles();
    auto it = sprite_tiles_by_pos.find(plane_key(3, x, y));
    if (it == sprite_tiles_by_pos.end() || it->second.palette != e.palette ||
        it->second.priority != e.priority)
      return 0u;
    return VkIndexedPlane::CellQuad::neighbor(it->second.pattern,
                                              it->second.flips);
  };
  auto draw_scene_pass = [&](uint8_t want_pri, int want_layer) {
    scene_quads.clear();
    // Spec 002 (R3): sprite quads go in their own batches, drawn with the
    // depth of their link-chain position; plane cells never touch depth.
    bool batch_sprites = false;
    // Spec 002 (R8): the scroll band of the batch (emu px; x1 <= x0 = none).
    int16_t batch_clip[4] = {0, 0, 0, 0};
    // The clip of an element in canvas px: a scroll band (R8) or the rows the
    // VDP draws a sprite on (R5). false = no clip (x1 <= x0).
    auto clip_rect = [&](const int16_t clip[4], VkRect2D &out) -> bool {
      if (clip[2] <= clip[0])
        return false;
      const int32_t x0 = (int32_t)std::lround(clip[0] * scene_sx + wide_dx);
      const int32_t x1 = (int32_t)std::lround(clip[2] * scene_sx + wide_dx);
      const int32_t y0 = (int32_t)std::lround(clip[1] * scene_sy);
      const int32_t y1 = (int32_t)std::lround(clip[3] * scene_sy);
      out = {{x0, y0},
             {(uint32_t)(x1 > x0 ? x1 - x0 : 0),
              (uint32_t)(y1 > y0 ? y1 - y0 : 0)}};
      return true;
    };
    VkRect2D elem_clip_rect{};
    auto element_clip = [&](const SceneElement &e) -> const VkRect2D * {
      const int16_t c[4] = {e.clip_x0, e.clip_y0, e.clip_x1, e.clip_y1};
      return clip_rect(c, elem_clip_rect) ? &elem_clip_rect : nullptr;
    };
    auto flush_quads = [&]() {
      if (scene_quads.empty())
        return;
      image_barrier(cmd, impl_->target_.image(),
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
      VkRect2D band{};
      const bool banded = clip_rect(batch_clip, band);
      impl_->indexed_.draw_cells(ctx, cmd, scene_quads.data(),
                                 scene_quads.size(), canvas.width,
                                 canvas.height, scene_scissor, batch_sprites,
                                 banded ? &band : nullptr);
      scene_quads.clear();
    };
    // Spec 002 (R2, RF-8.3): a sprite sub anchored in the scene, drawn at
    // depth `z` — or, when the session published depth parts for it, part by
    // part, each at the depth of the member it covers (pose_depth.h).
    auto draw_anchored_sub = [&](uint32_t si, float z, const VkRect2D *clip) {
      const AytherSpriteSub &sub = fv.sprite_subs[si];
      auto &parts = impl_->scratch_->part_subs;
      auto &part_z = impl_->scratch_->part_z;
      auto &part_flips = impl_->scratch_->part_flips;
      auto &part_tint = impl_->scratch_->part_tint;
      parts.clear();
      part_z.clear();
      part_flips.clear();
      part_tint.clear();
      const float qw = sub.w_px ? (float)sub.w_px : sub.w_tiles * 8.0f;
      const float qh = sub.h_px ? (float)sub.h_px : sub.h_tiles * 8.0f;
      const bool has_uv = sub.uw > 0.0f && sub.vh > 0.0f;
      const float su0 = has_uv ? sub.u0 : 0.0f, sv0 = has_uv ? sub.v0 : 0.0f;
      const float suw = has_uv ? sub.uw : 1.0f, svh = has_uv ? sub.vh : 1.0f;
      for (uint32_t k = 0;
           fv.sprite_partitions && k < fv.sprite_partition_count; ++k) {
        const SpritePartition &pt = fv.sprite_partitions[k];
        if (pt.sub != si || qw <= 0.0f || qh <= 0.0f)
          continue;
        AytherSpriteSub part = sub;
        part.screen_x = pt.x;
        part.screen_y = pt.y;
        part.w_px = pt.w;
        part.h_px = pt.h;
        part.w_tiles = (uint8_t)std::min<int>((pt.w + 7) / 8, 255);
        part.h_tiles = (uint8_t)std::min<int>((pt.h + 7) / 8, 255);
        part.u0 = su0 + suw * (float)(pt.x - sub.screen_x) / qw;
        part.v0 = sv0 + svh * (float)(pt.y - sub.screen_y) / qh;
        part.uw = suw * (float)pt.w / qw;
        part.vh = svh * (float)pt.h / qh;
        parts.push_back(part);
        part_z.push_back(session::chain_depth(pt.chain));
        part_flips.push_back(fv.sprite_sub_flips ? fv.sprite_sub_flips[si] : 0);
        for (int c = 0; c < 3; ++c)
          part_tint.push_back(
              fv.sprite_sub_tint ? fv.sprite_sub_tint[si * 3 + c] : 64);
      }
      const uint32_t emu_w = logical_w ? logical_w : Impl::kEmuW;
      const uint32_t emu_h = impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH;
      if (parts.empty()) {
        mark_sprite_draw(si, ro::DrawOutcome::in_pass);
        impl_->sprite_.set_depth(&z);
        impl_->sprite_.draw(
            ctx, cmd, impl_->target_.image(), fv.sprite_subs + si, 1, pack,
            emu_w, emu_h,
            fv.sprite_sub_flips ? fv.sprite_sub_flips + si : nullptr,
            fv.sprite_sub_tint ? fv.sprite_sub_tint + si * 3 : nullptr,
            fv.sprite_sub_slot ? fv.sprite_sub_slot + si : nullptr, nullptr, 0,
            clip);
      } else {
        mark_sprite_draw(si, ro::DrawOutcome::partitioned);
        impl_->sprite_.set_depth(part_z.data());
        impl_->sprite_.draw(ctx, cmd, impl_->target_.image(), parts.data(),
                            (uint32_t)parts.size(), pack, emu_w, emu_h,
                            part_flips.data(),
                            fv.sprite_sub_tint ? part_tint.data() : nullptr,
                            nullptr, nullptr, 0, clip);
      }
      impl_->sprite_.set_depth(nullptr);
    };
    for (uint32_t i = 0; i < fv.scene_count; ++i) {
      const SceneElement &e = fv.scene[i];
      if (e.priority != want_pri)
        continue;
      if (want_layer >= 0 && (int)e.layer != want_layer)
        continue;
      if (e.layer > 3 || !scene_vis[e.layer] || e.hidden)
        continue;
      if ((e.layer == 3) != batch_sprites || e.clip_x0 != batch_clip[0] ||
          e.clip_y0 != batch_clip[1] || e.clip_x1 != batch_clip[2] ||
          e.clip_y1 != batch_clip[3]) {
        flush_quads(); // R3: all sprites or all cells; R8: one scroll band
        batch_sprites = e.layer == 3;
        batch_clip[0] = e.clip_x0;
        batch_clip[1] = e.clip_y0;
        batch_clip[2] = e.clip_x1;
        batch_clip[3] = e.clip_y1;
      }
      // R3: the depth of this element's sprite pixels (originals and the HD
      // it anchors) — the first of the chain wins across both passes.
      const float sprite_z = session::chain_depth(e.chain);
      //  EM-8.3: sprites que entran y salen del área nueva.
      //
      // Con el ensanchado, un sprite que el VDP recorta contra el borde
      // nativo se dibuja ENTERO — se ve entrar y salir en vez de cortarse
      // en el aire, que es lo que la tarea pide y sale gratis: el pase de
      // sprites ya lleva el corrimiento y el canvas es más ancho.
      //
      // Lo que NO sale gratis es lo que aparece de yapa. Estacionar los
      // sprites que no se usan justo afuera de la pantalla es un idiom de
      // Genesis —siguen en la SAT, con su patrón, quietos— y ensanchar
      // los pone A LA VISTA: basura que el juego nunca quiso mostrar,
      // flotando en los laterales.
      //
      // La regla: un sprite entra si TOCA la pantalla nativa. Los que
      // están enteros afuera no se dibujan. No se puede distinguir «está
      // por entrar» de «está estacionado» —los dos son un sprite quieto
      // afuera— y de los dos errores posibles, mostrar basura es visible
      // y permanente, mientras que un sprite que aparece unos píxeles
      // tarde no se nota. Sin ensanchar la condición es vacía: el sprite
      // fuera de pantalla tampoco se veía antes.
      if (e.layer == 3 && logical_w > impl_->emu_w_ && impl_->emu_w_) {
        const int32_t x0 = e.x, x1 = e.x + (int32_t)e.w;
        if (x1 <= 0 || x0 >= (int32_t)impl_->emu_w_)
          continue;
      }
      // R-8 (): modo UV checker — la vista responde «¿qué falta?».
      //   cat 1: nunca autorado (sin asset) → el par de SU CAPA
      //   cat 2: autorado pero el asset NO cargó (negative-cache) → el
      //          par de ALERTA (rosa+negro), igual en las cuatro capas
      //   cat 0:           tiene asset → original atenuado; el HD dibuja
      //                    normal encima (el contraste salta solo).
      // Los efectos R-6 del elemento se ignoran acá: es una vista de
      // diagnóstico, no una composición.
      int checker_cat = 0;
      if (impl_->checker_) {
        if (!e.claimed)
          checker_cat = 1;
        else if (e.sub >= 0 && sub_texture_state(fv, e) == TextureState::failed)
          checker_cat = 2;
      }
      // Spec 002 (R6): the sprite sub that claims this element — its owner,
      // or the sub it anchors — must have its texture resident.
      const int32_t claim_sub =
          e.owner >= 0 ? e.owner : (e.sub_kind == 1 ? e.sub : -1);
      const bool resident_claim =
          e.layer == 3
              ? claim_sub < 0 || (uint32_t)claim_sub >= fv.sprite_sub_count ||
                    sub_resident[claim_sub] != 0
              : e.sub_kind != 2 || e.sub < 0 ||
                    (uint32_t)e.sub >= fv.plane_tile_sub_count ||
                    plane_resident[e.sub] != 0;
      const bool band_dropped = e.layer == 3 && claim_sub >= 0 &&
                                (uint32_t)claim_sub < band_drop.size() &&
                                band_drop[claim_sub] != 0;
      const bool hd_replaces = hd_on && e.claimed && resident_claim &&
                               !band_dropped && checker_cat == 0;
      const bool anchors_sprite_sub =
          e.layer == 3 && e.sub >= 0 && e.sub_kind == 1 &&
          (uint32_t)e.sub < fv.sprite_sub_count && impl_->sprite_ok_;
      if (hd_on && e.claimed && !resident_claim && !band_dropped &&
          !impl_->checker_ && anchors_sprite_sub) {
        // Not resident yet: the sub is still drawn in its pass (it draws
        // nothing until the texture lands) and the original follows below.
        flush_quads();
        mark_sprite_draw((uint32_t)e.sub, ro::DrawOutcome::in_pass);
        impl_->sprite_.set_dim(dim_spr, op_spr);
        draw_anchored_sub((uint32_t)e.sub, sprite_z, element_clip(e)); // R3/R2
      }
      if (hd_replaces && !impl_->checker_) {
        // El HD reemplaza al elemento. Si este es el ANCLA de un sub de
        // sprite, el sub se dibuja ACÁ (z de la escena, no lane plana).
        if (anchors_sprite_sub) {
          flush_quads();
          mark_sprite_draw((uint32_t)e.sub, ro::DrawOutcome::in_pass);
          impl_->sprite_.set_dim(dim_spr, op_spr);
          draw_anchored_sub((uint32_t)e.sub, sprite_z,
                            element_clip(e)); // R3/R2
        }
        // Ídem para un tile de plano de ALTA prioridad: su HD va en el
        // z de la cadena, no en la lane PlaneTilesHi — un sprite pri-1
        // (que la escena ordena DESPUÉS) queda delante, como en el
        // hardware (sp1 > A1: las letras del título de GA sobre el
        // isologotipo). La lane los saltea vía plane_hi_anchor.
        if (e.layer < 3 && e.sub_kind == 2 &&
            e.sub >= (int32_t)fv.plane_tile_sub_hi &&
            (uint32_t)e.sub < fv.plane_tile_sub_count && impl_->sprite_ok_ &&
            !plane_hi_drawn[e.sub]) {
          plane_hi_drawn[e.sub] = 1; // un set = cientos de elementos
          flush_quads();
          impl_->sprite_.set_dim(1.0f); // como la lane: atenuado por sub
          impl_->sprite_.draw(
              ctx, cmd, impl_->target_.image(), fv.plane_tile_subs + e.sub, 1,
              pack, logical_w ? logical_w : Impl::kEmuW,
              impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
              fv.plane_tile_flips ? fv.plane_tile_flips + e.sub : nullptr,
              plane_tile_tint.empty()
                  ? nullptr
                  : plane_tile_tint.data() + (size_t)e.sub * 3);
        }
        continue;
      }
      // R-6: efectos del elemento → uniform por quad. La SILUETA se
      // emite ANTES (detrás) como los mismos quads expandidos ~2px en
      // modo flat — resalta el contorno del elemento para la autoría.
      // R-8: en modo checker los efectos se pisan — cat 0 dibuja el
      // original ATENUADO (tinte 0.5×) para que lo sin mapear salte.
      // Focus overrides authoring tint and preserves 75% of the
      // element's opacity. Every draw path uses the same Q2.6 brightness.
      const bool dimmed =
          impl_->focus_layer_ >= 0 && (int)e.layer != impl_->focus_layer_;
      const uint32_t fx =
          impl_->checker_ ? 0xFF202020u
          : dimmed
              ? (unfocused_rgb | ((uint32_t)(e.fx_opacity * 3u / 4u) << 24))
              : (uint32_t)e.fx_tint[0] | ((uint32_t)e.fx_tint[1] << 8) |
                    ((uint32_t)e.fx_tint[2] << 16) |
                    ((uint32_t)e.fx_opacity << 24);
      const float ox = 2.f * scene_sx, oy = 2.f * scene_sy;
      // outline=true emite la SILUETA (expandida ~2px, modo flat);
      // false, el arte. Para multi-tile, TODAS las siluetas del
      // elemento van primero — si se intercalaran, la silueta de un
      // tile pisaría el borde del arte del anterior.
      // R-8: palabra de checker por celda — bit0 on · bit1 par · el
      // offset LOCAL del quad dentro del elemento (px de emu) ancla el
      // patrón al elemento (un tile suelto re-estampa, uno grande fluye).
      auto emit_cell = [&](float x, float y, uint16_t pattern, bool outline,
                           int lx, int ly, uint32_t nb0 = 0, uint32_t nb1 = 0,
                           uint32_t nb2 = 0, uint32_t nb3 = 0) {
        VkIndexedPlane::CellQuad q;
        q.pattern = pattern;
        q.pal = e.palette;
        q.flips = e.flips;
        //  fase 0: el centrado del ensanchado. Un solo lugar —
        // todas las celdas de escena pasan por acá— y con wide_dx = 0
        // (el caso sin ensanchar) la suma no cambia un píxel.
        x += wide_dx;
        if (outline) {
          q.x = x - ox;
          q.y = y - oy;
          q.w = 8.f * scene_sx + 2 * ox;
          q.h = 8.f * scene_sy + 2 * oy;
          q.flat_rgba = e.fx_outline;
        } else {
          q.x = x;
          q.y = y;
          q.w = 8.f * scene_sx;
          q.h = 8.f * scene_sy;
          q.fx = fx;
          // : «Mejorar por software» — el gate hd_on cubre
          // gratis el A/B «Original» () y el export sin HD; en
          // modo checker las vistas de autoría mandan.
          q.enhance = (hd_on && !impl_->checker_ && e.fx_enhance) ? 1 : 0;
          if (q.enhance) { // v2/v3: los 8 tiles vecinos
            q.nb0 = nb0;
            q.nb1 = nb1;
            q.nb2 = nb2;
            q.nb3 = nb3;
            q.enhance_k = e.fx_enhance_k; //
          }
          if (checker_cat)
            q.checker = 1u | (checker_cat == 2 ? 2u : 0u) |
                        // capa (bits 2-3): cada plano tiene su par
                        // de colores en el shader.
                        (((uint32_t)e.layer & 3u) << 2) |
                        ((uint32_t)(lx & 0xFFF) << 8) |
                        ((uint32_t)(ly & 0xFFF) << 20);
        }
        if (e.layer == 3)
          q.z = sprite_z; // R3
        scene_quads.push_back(q);
      };
      //  v2: sólo el quad mejorado resuelve vecinos (el resto no
      // paga nada). Se resuelven en espacio de PANTALLA: el shader
      // deshace los flips de cada tile al hacer el fetch.
      const bool want_nb = hd_on && !impl_->checker_ && e.fx_enhance;
      auto emit_element = [&](bool outline) {
        if (e.layer != 3) {
          uint32_t nb0 = 0, nb1 = 0, nb2 = 0, nb3 = 0;
          if (want_nb && !outline) {
            index_plane_cells();
            nb0 = plane_neighbor(e, -8, 0) | (plane_neighbor(e, 8, 0) << 14);
            nb1 = plane_neighbor(e, 0, -8) | (plane_neighbor(e, 0, 8) << 14);
            nb2 = plane_neighbor(e, -8, -8) | (plane_neighbor(e, 8, -8) << 14);
            nb3 = plane_neighbor(e, -8, 8) | (plane_neighbor(e, 8, 8) << 14);
          }
          emit_cell(e.x * scene_sx, e.y * scene_sy, e.pattern, outline, 0, 0,
                    nb0, nb1, nb2, nb3);
          return;
        }
        // Sprite: w×h tiles COLUMN-MAJOR desde el tile base; el flip
        // del metasprite espeja el orden de tiles Y cada tile (modelo
        // validado bit a bit por scene_inventory_smoke).
        const int wt = e.w / 8, ht = e.h / 8;
        // Tile que ocupa la celda de PANTALLA (dc, dr) del metasprite;
        // 0 = fuera del sprite. Todos comparten flips y paleta.
        auto tile_at = [&](int dc, int dr) -> uint32_t {
          if (dc < 0 || dr < 0 || dc >= wt || dr >= ht) // : otro sprite
            return sprite_neighbor(e, e.x + dc * 8, e.y + dr * 8);
          const int col = (e.flips & 1) ? wt - 1 - dc : dc;
          const int row = (e.flips & 2) ? ht - 1 - dr : dr;
          return VkIndexedPlane::CellQuad::neighbor(
              (uint16_t)((e.pattern + col * ht + row) & 0x7FF), e.flips);
        };
        for (int col = 0; col < wt; ++col)
          for (int row = 0; row < ht; ++row) {
            const int dc = (e.flips & 1) ? wt - 1 - col : col;
            const int dr = (e.flips & 2) ? ht - 1 - row : row;
            uint32_t nb0 = 0, nb1 = 0, nb2 = 0, nb3 = 0;
            if (want_nb && !outline) {
              nb0 = tile_at(dc - 1, dr) | (tile_at(dc + 1, dr) << 14);
              nb1 = tile_at(dc, dr - 1) | (tile_at(dc, dr + 1) << 14);
              nb2 = tile_at(dc - 1, dr - 1) | (tile_at(dc + 1, dr - 1) << 14);
              nb3 = tile_at(dc - 1, dr + 1) | (tile_at(dc + 1, dr + 1) << 14);
            }
            emit_cell((e.x + dc * 8) * scene_sx, (e.y + dr * 8) * scene_sy,
                      (uint16_t)((e.pattern + col * ht + row) & 0x7FF), outline,
                      dc * 8, dr * 8, nb0, nb1, nb2, nb3);
          }
      };
      if (e.fx_outline && !impl_->checker_)
        emit_element(true);
      emit_element(false);
      // R-8 con asset (cat 0): el sub inline del ancla dibuja NORMAL
      // sobre su original atenuado — «tiene asset» se ve, no se cuenta.
      if (hd_replaces && impl_->checker_ && e.layer == 3 && e.sub >= 0 &&
          e.sub_kind == 1 && (uint32_t)e.sub < fv.sprite_sub_count &&
          impl_->sprite_ok_) {
        flush_quads();
        mark_sprite_draw((uint32_t)e.sub, ro::DrawOutcome::in_pass);
        impl_->sprite_.draw(
            ctx, cmd, impl_->target_.image(), fv.sprite_subs + e.sub, 1, pack,
            logical_w ? logical_w : Impl::kEmuW,
            impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
            fv.sprite_sub_flips ? fv.sprite_sub_flips + e.sub : nullptr,
            fv.sprite_sub_tint ? fv.sprite_sub_tint + e.sub * 3 : nullptr,
            fv.sprite_sub_slot ? fv.sprite_sub_slot + e.sub : nullptr);
      }
    }
    flush_quads();
  };

  // R-7: el INIT del compose (uploads + clear al backdrop) va ANTES del
  // loop de capas — una Custom puede estar incluso DELANTE del plano B, y
  // dibujar antes de un clear diferido la borraría. El blit del fallback
  // sigue disparándose en la primera capa VDP.
  if (scene_ready) {
    impl_->indexed_.upload_vram(ctx, cmd, fv.scene_vram, fv.scene_vram_size);
    impl_->indexed_.upload_cram(ctx, cmd, fv.scene_cram, fv.scene_cram_size);
    const uint32_t bd = VkIndexedPlane::genesis_color_rgba(fv.scene_backdrop);
    VkClearColorValue cc{};
    cc.float32[0] = (float)((bd >> 0) & 0xFF) / 255.f;
    cc.float32[1] = (float)((bd >> 8) & 0xFF) / 255.f;
    cc.float32[2] = (float)((bd >> 16) & 0xFF) / 255.f;
    cc.float32[3] = 1.f;
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, impl_->target_.image(),
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &range);
    // Spec 002 (R3): the sprite layer's depth starts behind every sprite.
    // Kept in GENERAL; the previous contents are discarded each frame.
    if (impl_->target_.depth_image() != VK_NULL_HANDLE) {
      VkImageMemoryBarrier db{};
      db.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      db.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      db.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      db.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      db.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      db.image = impl_->target_.depth_image();
      db.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
      db.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      db.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &db);
      const VkClearDepthStencilValue far{1.0f, 0};
      const VkImageSubresourceRange drange{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0,
                                           1};
      vkCmdClearDepthStencilImage(cmd, impl_->target_.depth_image(),
                                  VK_IMAGE_LAYOUT_GENERAL, &far, 1, &drange);
      db.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
      db.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      db.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                         VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0,
                           nullptr, 0, nullptr, 1, &db);
    }
    scene_composed = true;
  }

  // Spec 002 (R4, RF-8.1/RF-8.4): with the scene composed, the LOW HD
  // backgrounds are drawn in their pass, before the pri-0 sprites: a low
  // plane tile sub right after the pass of ITS plane (the layer of the scene
  // cells it replaces), and the screen (Picture) and tile (TileSubs) lanes,
  // which have no plane, after the planes and before the sprites. Their lanes
  // in the stack then only serve the hybrid fallback.
  auto &lo_li = impl_->scratch_->plane_lo_layer;
  lo_li.assign(fv.plane_tile_sub_hi, 2);
  if (scene_composed)
    for (uint32_t i = 0; i < fv.scene_count; ++i) {
      const SceneElement &e = fv.scene[i];
      if (e.layer < 3 && e.sub_kind == 2 && e.sub >= 0 &&
          (uint32_t)e.sub < fv.plane_tile_sub_hi)
        lo_li[e.sub] = e.layer;
    }
  bool lo_lane_visible = true; // the eye of the «Fondo HD» lane
  for (const AytherLayer &B : stack.layers())
    if (B.kind == AytherLayerKind::PlaneTilesLo)
      lo_lane_visible = B.visible;
  auto draw_low_plane_subs = [&](int li) {
    if (!lo_lane_visible || !hd_on || !impl_->sprite_ok_ ||
        fv.plane_tile_sub_hi == 0)
      return;
    auto &subs = impl_->scratch_->lo_subs;
    auto &flips = impl_->scratch_->lo_flips;
    auto &tint = impl_->scratch_->lo_tint;
    auto &alpha = impl_->scratch_->lo_alpha;
    subs.clear();
    flips.clear();
    tint.clear();
    alpha.clear();
    for (uint32_t s = 0; s < fv.plane_tile_sub_hi; ++s) {
      if (lo_li[s] != li)
        continue;
      subs.push_back(fv.plane_tile_subs[s]);
      flips.push_back(fv.plane_tile_flips ? fv.plane_tile_flips[s] : 0);
      for (int c = 0; c < 3; ++c)
        tint.push_back(
            plane_tile_tint.empty() ? 64 : plane_tile_tint[(size_t)s * 3 + c]);
      alpha.push_back(plane_tile_alpha.empty() ? 255 : plane_tile_alpha[s]);
    }
    if (subs.empty())
      return;
    impl_->sprite_.set_dim(1.0f); // el atenuado va POR SUB (tinte + alpha)
    impl_->sprite_.draw(ctx, cmd, impl_->target_.image(), subs.data(),
                        (uint32_t)subs.size(), pack,
                        logical_w ? logical_w : Impl::kEmuW,
                        impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                        flips.data(), tint.data(), nullptr, alpha.data());
  };
  bool low_lanes_inline = false; // set while the sprite pass draws them
  std::function<void(const AytherLayer &)> draw_layer;
  draw_layer = [&](const AytherLayer &L) {
    switch (L.kind) {
    case AytherLayerKind::VdpPlaneB:
    case AytherLayerKind::VdpPlaneA:
    case AytherLayerKind::VdpWindow:
    case AytherLayerKind::VdpSprites: {
      // R-7: cada capa VDP dibuja SU pase pri-0 en SU posición del
      // stack — una Custom intercalada queda de verdad entre B y A. El
      // pri-1 de todas va en VdpFrente (sobre las lanes HD, R-5). La
      // visibilidad es por elemento (stack ∧ vdp_mask, sin canal).
      if (scene_composed) {
        const int li = L.kind == AytherLayerKind::VdpPlaneB   ? 0
                       : L.kind == AytherLayerKind::VdpPlaneA ? 1
                       : L.kind == AytherLayerKind::VdpWindow ? 2
                                                              : 3;
        if (li == 3) {
          // R4: the low HD backgrounds without a plane, and the low plane
          // subs no scene cell placed, before the pri-0 sprites.
          low_lanes_inline = true;
          for (const AytherLayer &B : stack.layers())
            if (B.kind == AytherLayerKind::TileSubs ||
                B.kind == AytherLayerKind::Picture)
              draw_layer(B);
          low_lanes_inline = false;
        }
        if (scene_vis[li])
          draw_scene_pass(0, li);
        if (li < 3)
          draw_low_plane_subs(li); // R4: the low HD cells of THIS plane
        // PANORÁMICA en el z de SU plano: la tira reemplaza celdas de
        // ESTA capa, así que sus quads van acá — encima del pase del
        // plano y DEBAJO de todo lo que sigue (A/Window/Sprites/pri-1).
        // En la lane global 4R tapaban lo de adelante (reporte
        // 2026-07-30). Convención: pano plane 0=A · 1=B ↔ li 0=B · 1=A.
        // : el VIDEO de la Cinemática en el z del plano más alto
        // de SU máscara. Antes se dibujaba a pantalla completa y opaco
        // en la lane 4V, así que tapaba los Sprites y el Window VIVOS
        // del juego durante todo el clip. Es la misma falla que tuvo la
        // Panorámica y se corrigió igual: inline en el pase del plano
        // que reemplaza. Convención: máscara bit0=A · bit1=B · bit2=Win
        // ↔ li 0=B · 1=A · 2=Window; el "más alto" es el mayor li, que
        // es el último que se dibuja antes de lo que debe quedar encima.
        //  decisión 3: con `video_front` el z no es el del plano
        // sino el del FRENTE (lane VdpFrente, más abajo). El dato lo
        // decide la sesión contando la prioridad VDP de las celdas
        // vivas — un Cuadro mayoritariamente pri-1 es un primer plano y
        // el video puesto atrás quedaría detrás de lo que viene a tapar.
        const int vid_li = (!fv.video_plane_mask || fv.video_front) ? -1
                           : (fv.video_plane_mask & 0x04)           ? 2
                           : (fv.video_plane_mask & 0x01)           ? 1
                           : (fv.video_plane_mask & 0x02)           ? 0
                                                                    : -1;
        if (li == vid_li && hd_on && impl_->sprite_ok_ && scene_vis[li] &&
            fv.video_y && fv.video_u && fv.video_v && fv.video_w &&
            fv.video_h) {
          const bool vdim = focusing && impl_->focus_layer_ != li;
          impl_->sprite_.set_dim(vdim ? unfocused_brightness : 1.0f,
                                 vdim ? kUnfocusedOpacity : 1.0f);
          impl_->sprite_.draw_video(
              ctx, cmd, impl_->target_.image(),
              static_cast<const uint8_t *>(fv.video_y), fv.video_y_stride,
              static_cast<const uint8_t *>(fv.video_u), fv.video_u_stride,
              static_cast<const uint8_t *>(fv.video_v), fv.video_v_stride,
              fv.video_w, fv.video_h, fv.video_seq);
        }
        const int pano_li = fv.panorama_plane == 0 ? 1 : 0;
        if (li == pano_li && li <= 1 && hd_on && impl_->sprite_ok_ &&
            pano_lane_vis && scene_vis[li] && fv.panorama_sub_count > 0) {
          // Acá la capa es EXACTA: la tira reemplaza celdas de ESTA.
          const bool pano_dim = focusing && impl_->focus_layer_ != li;
          impl_->sprite_.set_dim(pano_dim ? unfocused_brightness : 1.0f,
                                 pano_dim ? kUnfocusedOpacity : 1.0f);
          //  fase 0: la tira se mapea con el ancho LÓGICO — sus
          // coordenadas ya vienen en ese espacio desde la sesión. Sin
          // ensanchar, logical_w == impl_->emu_w_ y no cambia nada.
          // La tira ya viene en espacio LÓGICO desde la sesión, así
          // que no lleva el corrimiento de los quads nativos.
          impl_->sprite_.set_wide_offset(0.0f);
          impl_->sprite_.draw(ctx, cmd, impl_->target_.image(),
                              fv.panorama_subs, fv.panorama_sub_count, pack,
                              logical_w ? logical_w : Impl::kEmuW,
                              impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                              nullptr, fv.panorama_sub_tint); // fundido E1
          impl_->sprite_.set_wide_offset(wide_dx_emu);
        }
        break;
      }
      // Fallback (híbrido de R-1: frame sucio / sin escena / sin
      // shaders): el blit del emulador, exacto, UNA vez. Las capas
      // Custom intercaladas quedan aproximadas ese frame (transiciones).
      if (emu_blitted)
        break;
      emu_blitted = true;
      if (impl_->emu_tex_.is_ready()) {
        //  fase 0: el blit va CENTRADO en el ancho lógico, no a
        // todo el canvas. Mandarlo al canvas entero no ensancha nada:
        // ESTIRA el frame nativo, y la salida de 398 reescalada a 320
        // vuelve byte-idéntica a la nativa (medido: 0 píxeles
        // distintos) — o sea, cero campo de visión ganado con la
        // imagen deformada de yapa. Los lados quedan para la tira.
        // Sin ensanchar, wide_dx = 0 y bw == canvas.width exacto
        // (scene_sx = canvas.width / impl_->emu_w_), así que el blit es el de
        // siempre hasta el píxel.
        // Sin ancho de frame conocido (`impl_->emu_w_ == 0`: FrameView
        // sintética de los oráculos GPU) no hay espacio lógico contra
        // el cual centrar, y el blit va al canvas entero como siempre.
        // Derivarlo igual daba una imagen del tamaño de la textura en
        // un canvas más grande — lo que rompió video_shader_smoke.
        const uint32_t src_w =
            impl_->emu_w_ ? impl_->emu_w_ : impl_->emu_tex_.width();
        const int32_t bx = static_cast<int32_t>(wide_dx + 0.5f);
        const int32_t bw =
            logical_w ? static_cast<int32_t>(
                            static_cast<float>(src_w) * scene_sx + 0.5f)
                      : static_cast<int32_t>(canvas.width);
        VkImageBlit emu = full_to_rect(
            src_w, impl_->emu_h_ ? impl_->emu_h_ : impl_->emu_tex_.height(), bx,
            0, bw, static_cast<int32_t>(canvas.height));
        blit_tex(cmd, impl_->emu_tex_, impl_->target_.image(), &emu, 1,
                 VK_FILTER_NEAREST);
      }
      break;
    }
    case AytherLayerKind::TileSubs: {
      // 4. HD tile substitutions -> offscreen regions (LINEAR), batched by
      // texture
      //    (sort by VkTexture* so repeats of the same tile share one
      //    transition). Skipped in Original mode (hd_on=false) — emu frame
      //    only.
      if (scene_composed && !low_lanes_inline)
        break; // R4: drawn before the pri-0 sprites
      if (L.visible && hd_on && pack && fv.tile_sub_count > 0) {
        // Mismo sistema de coordenadas que el blit del emu: las dims del
        // FRAME actual (el fb cambia de modo de video), no las de
        // impl_->emu_tex_.
        const float sx =
            static_cast<float>(canvas.width) /
            static_cast<float>(impl_->emu_w_ ? impl_->emu_w_ : Impl::kEmuW);
        const float sy =
            static_cast<float>(canvas.height) /
            static_cast<float>(impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH);

        auto &items = impl_->scratch_->tile_items;
        items.clear();

        for (uint32_t i = 0; i < fv.tile_sub_count; ++i) {
          VkTexture *tex = impl_->tile_cache_.get_or_load(
              fv.tile_subs[i].asset_path, pack, ctx, cmd);
          if (!tex)
            continue;
          const int32_t dx =
              static_cast<int32_t>(fv.tile_subs[i].tile_x * 8u * sx);
          const int32_t dy =
              static_cast<int32_t>(fv.tile_subs[i].tile_y * 8u * sy);
          const int32_t dw = static_cast<int32_t>(8u * sx + 0.5f);
          const int32_t dh = static_cast<int32_t>(8u * sy + 0.5f);
          items.push_back(
              {tex, full_to_rect(tex->width(), tex->height(), dx, dy, dw, dh)});
        }

        std::sort(
            items.begin(), items.end(),
            [](const FrameScratch::TileItem &a,
               const FrameScratch::TileItem &b) { return a.tex < b.tex; });

        auto &group = impl_->scratch_->tile_group;
        size_t j = 0;
        while (j < items.size()) {
          VkTexture *tex = items[j].tex;
          group.clear();
          while (j < items.size() && items[j].tex == tex)
            group.push_back(items[j++].region);
          blit_tex(cmd, *tex, impl_->target_.image(), group.data(),
                   static_cast<uint32_t>(group.size()), VK_FILTER_LINEAR);
        }
      }
      break;
    }
    case AytherLayerKind::Video: {
      // 4V. VIDEO de la Cinemática () — misma ranura que 4Q y por delante de
      //     ella: son MUTUAMENTE EXCLUYENTES por construcción (la sesión emite
      //     el quad del Cuadro o los píxeles del video, nunca los dos — ver el
      //     enrutado del `pick` en ayther_session.cpp). Hereda la semántica
      //     declarada abajo para 4Q: cubre el 100% y es opaco, así que la
      //     Dibujo y los glifos autorados sobre esa misma pantalla se siguen
      //     dibujando ENCIMA.
      // : con escena compuesta el video ya se dibujó INLINE en el
      //     pase del plano más alto de su máscara (arriba). Acá queda
      //     sólo el FALLBACK del híbrido, igual que 4R — y sólo cuando
      //     NO hay máscara conocida, porque sin ella no hay dónde
      //     ponerlo y pantalla completa es la degradación de siempre.
      if ((!scene_composed || !fv.video_plane_mask) && L.visible && hd_on &&
          impl_->sprite_ok_ && fv.video_y && fv.video_u && fv.video_v &&
          fv.video_w && fv.video_h) {
        impl_->sprite_.set_dim(dim_bg, op_bg);
        impl_->sprite_.draw_video(
            ctx, cmd, impl_->target_.image(),
            static_cast<const uint8_t *>(fv.video_y), fv.video_y_stride,
            static_cast<const uint8_t *>(fv.video_u), fv.video_u_stride,
            static_cast<const uint8_t *>(fv.video_v), fv.video_v_stride,
            fv.video_w, fv.video_h, fv.video_seq);
      }
      break;
    }
    case AytherLayerKind::Picture: {
      // 4Q. CUADRO (CU001) — pantalla estática completa reemplazada por UN
      // asset.
      //     Va ANTES de 4P a propósito: el Cuadro es opaco y cubre el 100%, así
      //     que un Dibujo o un glifo autorado sobre esa misma pantalla se
      //     sigue dibujando ENCIMA (el menú cuyo texto cambia). Y como cubre
      //     todo, no hace falta suprimir los tiles originales — se evita la
      //     latencia de 1 frame del canal de supresión.
      if (scene_composed && !low_lanes_inline)
        break; // R4: drawn before the pri-0 sprites
      if (L.visible && hd_on && impl_->sprite_ok_ && fv.screen_sub_count > 0) {
        impl_->sprite_.set_dim(dim_bg, op_bg);
        impl_->sprite_.draw(ctx, cmd, impl_->target_.image(), fv.screen_subs,
                            fv.screen_sub_count, pack,
                            logical_w ? logical_w : Impl::kEmuW,
                            impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH);
      }
      break;
    }
    case AytherLayerKind::Panorama: {
      // 4R. PANORÁMICA (CU003) — con escena compuesta los quads ya se
      //     dibujaron INLINE en el pase del plano de la tira (el z del
      //     plano que reemplazan — en esta lane global tapaban A/Window/
      //     Sprites, reporte 2026-07-30). Acá queda sólo el FALLBACK del
      //     híbrido (frame sucio/sin escena): sobre el blit, aproximado.
      if (!scene_composed && L.visible && hd_on && impl_->sprite_ok_ &&
          fv.panorama_sub_count > 0) {
        impl_->sprite_.set_dim(dim_bg, op_bg);
        //  fase 0: la tira ya viene en espacio LÓGICO desde la
        // sesión (su rect trae el centrado sumado), igual que en el
        // camino inline. Dejar puesto el offset de los quads nativos la
        // corre el centrado DOS VECES — 39 px de más con ancho 398, que
        // a ojo se lee como «la Panorámica está mal anclada» y no como
        // un defecto del ensanchado.
        impl_->sprite_.set_wide_offset(0.0f);
        impl_->sprite_.draw(ctx, cmd, impl_->target_.image(), fv.panorama_subs,
                            fv.panorama_sub_count, pack,
                            logical_w ? logical_w : Impl::kEmuW,
                            impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                            nullptr, fv.panorama_sub_tint); // fundido E1
        impl_->sprite_.set_wide_offset(wide_dx_emu);
      }
      break;
    }
    case AytherLayerKind::PlaneTilesLo: {
      // 4P. HD plane-tile overlay (Fase 2c) -> reusa el pase de sprites (quads
      // 1×1
      //     pixel-precisos con alpha), resueltos scroll-aware por
      //     AytherSession. Los de BAJA prioridad ([0,hi)) van ANTES de los
      //     sprites → fondo HD DEBAJO de los sprites. `plane_tile_flips` vuelca
      //     la variante volteada del patrón. SIN gate de pack: VkSprite::draw
      //     cae al disco para assets sueltos, así la autoría en Editar
      //     previsualiza el fondo HD antes de construir un pack.
      if (scene_composed)
        break; // R4: drawn in the pass of each plane
      if (L.visible && hd_on && impl_->sprite_ok_ && fv.plane_tile_sub_hi > 0) {
        impl_->sprite_.set_dim(1.0f); // el atenuado va POR SUB (tinte + alpha)
        impl_->sprite_.draw(
            ctx, cmd, impl_->target_.image(), fv.plane_tile_subs,
            fv.plane_tile_sub_hi, pack, logical_w ? logical_w : Impl::kEmuW,
            impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH, fv.plane_tile_flips,
            plane_tile_tint.empty() ? nullptr : plane_tile_tint.data(),
            nullptr, // slots: los tiles no se solapan por SAT
            plane_tile_alpha.empty() ? nullptr : plane_tile_alpha.data());
      }
      break;
    }
    case AytherLayerKind::SpritesHd: {
      // 4S. HD sprite overlay -> the offscreen (alpha-blended over emu+tiles).
      //     VkSprite::draw barriers TRANSFER_DST->COLOR_ATTACHMENT, runs its
      //     render pass (loadOp=LOAD), and leaves the offscreen back in
      //     TRANSFER_DST. Skipped in Original mode (hd_on=false). SIN gate de
      //     pack (igual que el pase de tiles de plano 4P): VkSprite::draw cae
      //     al disco para los assets de las asignaciones sueltas (assign_sprite
      //     con ruta de disco) → la preview HD de una pose se ve en vivo en
      //     Animar/Editar sin construir un pack. Los subs de pack (rutas del
      //     .ay) sólo aparecen con el pack cargado.
      if (L.visible && hd_on && impl_->sprite_ok_ && fv.sprite_sub_count > 0) {
        impl_->sprite_.set_dim(dim_spr, op_spr);
        if (scene_composed) {
          // R-5 2b: los subs con ancla los resuelve la escena (los
          // dibuja en el z de la cadena, o los OMITE si el ancla está
          // oculta); acá sólo el resto (sin ancla — slot 255 /
          // entity-like) para no duplicarlos encima.
          for (uint32_t si = 0; si < fv.sprite_sub_count; ++si) {
            if ((si < sub_has_anchor.size() && sub_has_anchor[si]) ||
                band_drop[si] != 0)
              continue;
            mark_sprite_draw(si, ro::DrawOutcome::lane);
            impl_->sprite_.draw(
                ctx, cmd, impl_->target_.image(), fv.sprite_subs + si, 1, pack,
                logical_w ? logical_w : Impl::kEmuW,
                impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                fv.sprite_sub_flips ? fv.sprite_sub_flips + si : nullptr,
                fv.sprite_sub_tint ? fv.sprite_sub_tint + si * 3 : nullptr,
                fv.sprite_sub_slot ? fv.sprite_sub_slot + si : nullptr);
          }
        } else {
          // HÍBRIDO: los subs pri-1 NO van acá — el hardware los
          // dibuja DELANTE del plano de alta prioridad (sp1 > A1:
          // las letras del título de GA sobre el isologotipo), así
          // que se difieren a después de la lane PlaneTilesHi.
          for (uint32_t si = 0; si < fv.sprite_sub_count; ++si) {
            if ((fv.sprite_sub_prio && fv.sprite_sub_prio[si]) ||
                band_drop[si] != 0)
              continue;
            mark_sprite_draw(si, ro::DrawOutcome::lane);
            impl_->sprite_.draw(
                ctx, cmd, impl_->target_.image(), fv.sprite_subs + si, 1, pack,
                logical_w ? logical_w : Impl::kEmuW,
                impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                fv.sprite_sub_flips ? fv.sprite_sub_flips + si : nullptr,
                fv.sprite_sub_tint ? fv.sprite_sub_tint + si * 3 : nullptr,
                fv.sprite_sub_slot ? fv.sprite_sub_slot + si : nullptr);
          }
        }
      }
      break;
    }
    case AytherLayerKind::Mode3: {
      // 4M. Modo 3: sustitución HD POR INSTANCIA (RAM anchoring) — misma lane
      // que los
      //     sprites (VkSprite::draw), un quad por entidad anclada con asset,
      //     sobre los per-sprite subs (la asignación por instancia es la
      //     intención más específica). SIN gate de pack (como 4P): la autoría
      //     en vivo asigna archivos sueltos y VkSprite cae al disco. (: con el
      //     compose de Editar activo, los quads se RE-DIBUJAN después del 4C —
      //     ver 4M-bis abajo.)
      if (L.visible && hd_on && impl_->sprite_ok_ && fv.entity_sub_count > 0) {
        impl_->sprite_.set_dim(dim_spr, op_spr);
        impl_->sprite_.draw(ctx, cmd, impl_->target_.image(), fv.entity_subs,
                            fv.entity_sub_count, pack,
                            logical_w ? logical_w : Impl::kEmuW,
                            impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH);
      }
      break;
    }
    case AytherLayerKind::Anim: {
      // 4A. Animaciones C-S2: frames HD de sheet EN FASE con el juego —
      // sub-rect
      //     (UV) del sheet al bbox observado (Pop) o al transform tweeneado
      //     (Nivel 1, dst float sub-píxel). Misma lane alpha-blend que los
      //     sprites.
      if (L.visible && hd_on && impl_->sprite_ok_ && fv.anim_frame_count > 0) {
        impl_->sprite_.set_dim(dim_spr, op_spr);
        impl_->sprite_.draw_anim(ctx, cmd, impl_->target_.image(),
                                 fv.anim_frames, fv.anim_frame_count, pack,
                                 logical_w ? logical_w : Impl::kEmuW,
                                 impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH);
      }
      break;
    }
    case AytherLayerKind::VdpFrente: {
      // R-5 parte 2b: el PRIMER PLANO ORIGINAL — elementos pri-1 de la
      // escena sobre las lanes HD de fondo/sprites. Reemplaza al compose
      // 4C: lo que el VDP dibuja delante (texto, arcos, wipes) queda
      // delante del HD sin doble render ni supresión. Sólo en frames
      // compuestos (el blit del fallback ya trae todo el frame).
      if (L.visible && scene_composed)
        draw_scene_pass(1, -1);
      //  decisión 3: el video del Cuadro pri-1 va ACÁ, después del
      // pase de primer plano — es el «flash a pantalla completa» de una
      // cinemática, y lo que viene a tapar es justamente lo que se acaba
      // de dibujar. Puesto antes del pase quedaría detrás de ello, que es
      // el defecto que la decisión evita.
      if (L.visible && scene_composed && fv.video_front &&
          fv.video_plane_mask && hd_on && impl_->sprite_ok_ && fv.video_y &&
          fv.video_u && fv.video_v && fv.video_w && fv.video_h) {
        impl_->sprite_.set_dim(1.0f);
        impl_->sprite_.draw_video(
            ctx, cmd, impl_->target_.image(),
            static_cast<const uint8_t *>(fv.video_y), fv.video_y_stride,
            static_cast<const uint8_t *>(fv.video_u), fv.video_u_stride,
            static_cast<const uint8_t *>(fv.video_v), fv.video_v_stride,
            fv.video_w, fv.video_h, fv.video_seq);
      }
      break;
    }
    case AytherLayerKind::PlaneTilesHi: {
      // 4P-hi. HD plane-tile overlay — ALTA prioridad ([hi,count)): SOBRE los
      // sprites
      //        pri-0 (tiles de Plano A de primer plano que el VDP dibuja
      //        delante del sprite). Con escena compuesta, los que tienen
      //        elemento en la cadena ya se dibujaron INLINE en el pase pri-1 (z
      //        real) — acá solo el resto (fallback, mismo patrón que la
      //        Panorámica).
      if (L.visible && hd_on && impl_->sprite_ok_ &&
          fv.plane_tile_sub_count > fv.plane_tile_sub_hi) {
        impl_->sprite_.set_dim(1.0f);
        if (scene_composed) {
          for (uint32_t pi = fv.plane_tile_sub_hi; pi < fv.plane_tile_sub_count;
               ++pi) {
            if (pi < plane_hi_anchor.size() && plane_hi_anchor[pi])
              continue;
            impl_->sprite_.draw(ctx, cmd, impl_->target_.image(),
                                fv.plane_tile_subs + pi, 1, pack,
                                logical_w ? logical_w : Impl::kEmuW,
                                impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                                fv.plane_tile_flips + pi,
                                plane_tile_tint.empty()
                                    ? nullptr
                                    : plane_tile_tint.data() + (size_t)pi * 3);
          }
        } else {
          impl_->sprite_.draw(ctx, cmd, impl_->target_.image(),
                              fv.plane_tile_subs + fv.plane_tile_sub_hi,
                              fv.plane_tile_sub_count - fv.plane_tile_sub_hi,
                              pack, logical_w ? logical_w : Impl::kEmuW,
                              impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                              fv.plane_tile_flips + fv.plane_tile_sub_hi,
                              plane_tile_tint.empty()
                                  ? nullptr
                                  : plane_tile_tint.data() +
                                        (size_t)fv.plane_tile_sub_hi * 3);
        }
      }
      // HÍBRIDO: los sprites HD pri-1 diferidos de la lane SpritesHd —
      // el hardware los pone DELANTE del plano de alta prioridad. Van
      // con el atenuado y la visibilidad de SU lane (son sprites).
      if (!scene_composed && spr_lane_visible && hd_on && impl_->sprite_ok_ &&
          fv.sprite_sub_count > 0 && fv.sprite_sub_prio) {
        impl_->sprite_.set_dim(dim_spr, op_spr);
        for (uint32_t si = 0; si < fv.sprite_sub_count; ++si) {
          if (!fv.sprite_sub_prio[si] || band_drop[si] != 0)
            continue;
          mark_sprite_draw(si, ro::DrawOutcome::lane);
          impl_->sprite_.draw(
              ctx, cmd, impl_->target_.image(), fv.sprite_subs + si, 1, pack,
              logical_w ? logical_w : Impl::kEmuW,
              impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
              fv.sprite_sub_flips ? fv.sprite_sub_flips + si : nullptr,
              fv.sprite_sub_tint ? fv.sprite_sub_tint + si * 3 : nullptr,
              fv.sprite_sub_slot ? fv.sprite_sub_slot + si : nullptr);
        }
      }
      break;
    }
    case AytherLayerKind::Custom: {
      // R-7 (): la capa insertada dibuja su LÁMINA tileada en su
      // posición del stack, movida por el ratio de parallax. Scroll:
      // DERIVADO de un plano (ancla B/A × factor — cámara EM-1
      // des-wrapeada si el tracking es secuencial; si no, el H wrapeado
      // del frame, mismo signo) o DECLARADO contra la cámara de nivel.
      // hd_on: el Acetato es contenido HD AGREGADO — en modo Original no
      // se dibuja, como toda lane HD. Antes lo ignoraba y con GATE por
      // Cuadro quedaba inconsistente: el matcher solo corre con HD ON,
      // así que el acetato gateado desaparecía y el global no (reporte
      // «no aparece todas las veces», 2026-08-18).
      if (!hd_on)
        break;
      const AytherLayerContent &cc = L.content;
      if (!L.visible || !cc.asset[0] || !cc.img_w || !cc.img_h ||
          !impl_->sprite_ok_)
        break;
      // : condición de aparición — atado a un Cuadro, el Acetato
      // existe sólo mientras ese Cuadro matchea. El matcher ya trae su
      // propia estabilidad (score/histéresis); acá no se agrega otra.
      // : con VARIOS Cuadros, abre si matchea CUALQUIERA (exacto
      // contra screen_match_id; presencia contra los presentes).
      if (!overlay_gate_open(cc, fv.screen_match_id, fv.screen_presence_ids,
                             fv.screen_presence_count))
        break;
      if (impl_->layer_row_ < impl_->layer_rows_.size())
        impl_->layer_rows_[impl_->layer_row_].gate_open = cc.gated();
      // : el paso vigente de la animación — función pura del frame
      // de la toma (seek atrás y pausa dan el mismo cuadro). Un paso sin
      // lámina declarada cae al paso 0, nunca a un quad vacío.
      const uint32_t astep =
          overlay_animation_step(fv.frame_index, cc.anim_ticks, cc.anim_count);
      const char *use_asset = astep == 0 ? cc.asset : cc.anim[astep - 1];
      if (!use_asset[0])
        use_asset = cc.asset;
      // Spec 002 (R6, D22): Custom layers obey the same deterministic
      // residency rule as every other textured replacement. This also keeps
      // the draw report truthful: a pending/failed sheet is not reported as
      // drawn and cannot pop in according to worker timing.
      if (!resident_now(use_asset, 0))
        break;
      float h = 0.f;
      if (cc.anchor <= 1) {
        const int plane =
            cc.anchor == 0 ? 1 : 0; // 0=B → hscroll[1] · 1=A → [0]
        // : con patrón (tile_mode 1) la posición sólo importa MOD
        // img_w y el hscroll CRUDO del frame es exacto (mismo criterio
        // que el término vertical). La cámara EM-1 des-wrapeada
        // arrastra en VIVO el residuo de las pantallas anteriores
        // (logo→demos→título) y correría la costura del wrap de la
        // lámina al medio del cielo. Fila única sigue con la cámara:
        // una lámina más larga que el wrap de 512 necesita recorrido.
        if (cc.tile_mode == 1)
          h = (float)fv.plane_hscroll[plane];
        else
          h = fv.plane_cam_valid ? -(float)fv.plane_cam_x[plane]
                                 : (float)fv.plane_hscroll[plane];
      } else {
        // declarado: ratio propio contra la cámara de nivel (plano A).
        h = fv.plane_cam_valid ? -(float)fv.plane_cam_x[0]
                               : (float)fv.plane_hscroll[0];
      }
      // : deriva propia en px/s, SUMADA al offset de parallax. El
      // término temporal es función PURA del frame de la toma (frame/fps
      // de timing) — nunca reloj de pared ni acumulador: seek atrás y
      // pausa tienen que dar el mismo píxel (replay byte-exacto; el
      // precedente del tint rancio de la Panorámica y el subdesborde del
      // AnimationPlayer son exactamente este bug en otras capas).
      const double t =
          fv.fps_timing > 1.0 ? (double)fv.frame_index / fv.fps_timing : 0.0;
      float off =
          std::fmod(h * cc.factor + (float)(cc.drift_x * t), (float)cc.img_w);
      if (off > 0.f)
        off -= (float)cc.img_w;
      auto &strip = impl_->scratch_->overlay_strip;
      strip.clear();
      const int ew = (int)(impl_->emu_w_ ? impl_->emu_w_ : Impl::kEmuW);
      const int eh = (int)(impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH);
      // : fila única a `y` (default, ni un píxel distinto de hoy) o
      // tileado en X e Y desde el offset vertical (cubrir la pantalla con
      // un patrón sin exigir un PNG tan alto como el canvas). El drift_y
      // en fila única mueve la fila; en 2D rota el patrón (wrap).
      // Anclaje VERTICAL (reporte 2026-08-18: el cielo del título
      // scrollea en Y toda la toma y el acetato quedaba fijo). Misma
      // convención del VDP que el término horizontal: la línea y muestra
      // la fila (y + vscroll) del plano => el contenido sube cuando
      // vscroll crece => la lámina anclada RESTA el vscroll. `factor`
      // escala ambos ejes (es el ratio del ancla, no un parámetro
      // horizontal).
      const int vplane = (cc.anchor == 0) ? 1 : 0;
      const float vanchor = -(float)fv.plane_vscroll[vplane] * cc.factor;
      float y0 = (float)cc.y + vanchor + (float)(cc.drift_y * t);
      if (cc.tile_mode == 1) {
        y0 = std::fmod(y0, (float)cc.img_h);
        if (y0 > 0.f)
          y0 -= (float)cc.img_h;
      }
      // Guarda del caso patológico (): con img chico y tileado 2D los
      // quads crecen por producto — tope + log al recortar, nunca en
      // silencio (mismo criterio que kMaxPlaneSetMembers).
      constexpr size_t kMaxOverlayQuads = 512;
      bool clipped = false;
      // AJUSTE A PANTALLA: un solo quad estirado al canvas visible del
      // frame — GA conmuta H32/H40 y el marco de 320 quedaba cortado a
      // la derecha en el título de 256. Ignora anclaje/tile/deriva.
      if (cc.fit) {
        AytherSpriteSub sub{};
        std::snprintf(sub.asset_path, sizeof(sub.asset_path), "%s", use_asset);
        sub.screen_x = 0;
        sub.screen_y = 0;
        sub.w_tiles = (uint8_t)std::min(255, (ew + 7) / 8);
        sub.h_tiles = (uint8_t)std::min(255, (eh + 7) / 8);
        sub.w_px = (uint16_t)ew;
        sub.h_px = (uint16_t)eh;
        sub.palette = 0xFF;
        sub.synth_pal = 0xFF;
        sub.uw = 1.f;
        sub.vh = 1.f;
        strip.push_back(sub);
      } else {
        //  fidelidad estricta: en modo VS (vscroll por columna, reg 11
        // bit 2) el plano ancla scrollea en tiras de 16 px con fase propia
        // — las nubes del título de GA son 16 tiras a dos velocidades. El
        // acetato anclado dibuja POR TIRA: cada una recorta su banda de la
        // lámina (sub-rect UV) y la desplaza con SU columna de VSRAM.
        // Fuera del modo VS, o con anclaje declarado, el camino de siempre
        // (byte-exacto para los oráculos).
        const bool percol = fv.vs_two_cell && cc.anchor <= 1;
        if (!percol) {
          for (float y = y0;;) {
            for (float x = off; x < (float)ew; x += (float)cc.img_w) {
              if (strip.size() >= kMaxOverlayQuads) {
                clipped = true;
                break;
              }
              AytherSpriteSub sub{};
              std::snprintf(sub.asset_path, sizeof(sub.asset_path), "%s",
                            use_asset);
              sub.screen_x = (int16_t)std::lround(x);
              sub.screen_y = (int16_t)std::lround(y);
              sub.w_tiles = (uint8_t)std::min(255, (cc.img_w + 7) / 8);
              sub.h_tiles = (uint8_t)std::min(255, (cc.img_h + 7) / 8);
              sub.w_px = cc.img_w;
              sub.h_px = cc.img_h;
              sub.palette = 0xFF; // sin ancla E1 (no tinta con la CRAM)
              sub.synth_pal = 0xFF;
              sub.uw = 1.f;
              sub.vh = 1.f; // quad completo (u0/v0 = 0)
              strip.push_back(sub);
            }
            y += (float)cc.img_h;
            if (clipped || cc.tile_mode != 1 || y >= (float)eh)
              break;
          }
        } else {
          for (int s = 0; s * 16 < ew && !clipped; ++s) {
            const float sx0 = (float)(s * 16);
            const float sx1 = (float)std::min(s * 16 + 16, ew);
            const int ci = std::min(s, 19);
            // Misma convención que el término global: la lámina
            // anclada RESTA el vscroll (de SU columna).
            const float vs =
                -(float)fv.plane_vscroll_col[vplane][ci] * cc.factor;
            float ys = (float)cc.y + vs + (float)(cc.drift_y * t);
            if (cc.tile_mode == 1) {
              ys = std::fmod(ys, (float)cc.img_h);
              if (ys > 0.f)
                ys -= (float)cc.img_h;
            }
            for (float y = ys;;) {
              // Segmentos: intersección de la tira con los quads que
              // tilean en X desde `off` (recorte por sub-rect UV).
              for (float x = off; x < sx1; x += (float)cc.img_w) {
                const float ix0 = std::max(x, sx0);
                const float ix1 = std::min(x + (float)cc.img_w, sx1);
                if (ix1 <= ix0)
                  continue;
                if (strip.size() >= kMaxOverlayQuads) {
                  clipped = true;
                  break;
                }
                AytherSpriteSub sub{};
                std::snprintf(sub.asset_path, sizeof(sub.asset_path), "%s",
                              use_asset);
                sub.screen_x = (int16_t)std::lround(ix0);
                sub.screen_y = (int16_t)std::lround(y);
                const int segw = (int)std::lround(ix1 - ix0);
                sub.w_tiles = (uint8_t)std::min(255, (segw + 7) / 8);
                sub.h_tiles = (uint8_t)std::min(255, (cc.img_h + 7) / 8);
                sub.w_px = (uint16_t)segw;
                sub.h_px = cc.img_h;
                sub.palette = 0xFF;
                sub.synth_pal = 0xFF;
                sub.u0 = (ix0 - x) / (float)cc.img_w;
                sub.uw = (ix1 - ix0) / (float)cc.img_w;
                sub.vh = 1.f;
                strip.push_back(sub);
              }
              y += (float)cc.img_h;
              if (clipped || cc.tile_mode != 1 || y >= (float)eh)
                break;
            }
          }
        }
      } // fin del camino anclado/tileado (cc.fit lo saltea entero)
      if (clipped) {
        static uint64_t warned = 0; // 1.ª vez y luego cada ~10 s clippeados
        if (warned++ % 600 == 0)
          ayther::log::write(ayther::log::Severity::Warning, "renderer",
                             "acetato_tileado_d_recortado",
                             "Acetato \"%s\": tileado 2D"
                             " recortado a %zu quads (img %ux%u sobre %dx%d)",
                             cc.asset, kMaxOverlayQuads, cc.img_w, cc.img_h, ew,
                             eh);
      }
      if (!strip.empty()) {
        // : opacidad por-quad (reusa el canal de alphas de ) y
        // modo de mezcla por llamada. Neutro (opacity=1, blend=0) pasa
        // nullptr/0 → exactamente la ruta de siempre, byte-exacta.
        // Limitación anotada: con opacity<1 el alpha por-quad REEMPLAZA
        // la opacidad de set_dim (atenuado de capa enfocada), no la
        // compone — mismo contrato que los tiles de plano.
        float op = cc.opacity < 0.f ? 0.f : cc.opacity > 1.f ? 1.f : cc.opacity;
        // : parpadeo determinista — función PURA del frame de la
        // toma (mismo contrato que la deriva  y el paso :
        // seek atrás y pausa dan el mismo píxel). amp 0 = apagado.
        if (cc.flicker_amp > 0.f) {
          const uint32_t fstep = cc.flicker_ticks
                                     ? fv.frame_index / cc.flicker_ticks
                                     : fv.frame_index;
          op *= 1.f - (cc.flicker_amp < 1.f ? cc.flicker_amp : 1.f) *
                          overlay_flicker_factor(fstep);
        }
        auto &alphas = impl_->scratch_->overlay_alphas;
        const uint8_t *ap = nullptr;
        if (op < 1.f) {
          alphas.assign(strip.size(), (uint8_t)std::lround(op * 255.f));
          ap = alphas.data();
        }
        // : tinte E1 de la lámina — razón live/ref POR CANAL de la
        // línea CRAM ancla, la misma fórmula de las poses (Q2.6, 64 =
        // neutro). Sin CRAM de escena (core stock, frame no compuesto)
        // no hay dato: se dibuja sin tinte, como siempre. El promedio
        // salta el índice 0 (transparente), igual que el peak-hold.
        auto &tintq = impl_->scratch_->overlay_tint;
        const uint8_t *tp = nullptr;
        if (cc.pal_line < 4 &&
            (cc.ref_rgb[0] | cc.ref_rgb[1] | cc.ref_rgb[2]) && fv.scene_cram &&
            fv.scene_cram_size >= (size_t)(cc.pal_line + 1) * 32) {
          double live[3] = {0, 0, 0};
          // : sólo los índices de la máscara (los que la lámina
          // usa) — el resto de la línea diluye la razón live/ref.
          const uint16_t tmask = cc.tint_mask ? cc.tint_mask : (uint16_t)0xFFFE;
          int tn = 0;
          for (int i = 0; i < 16; ++i) {
            if (!(tmask & (1u << i)))
              continue;
            const size_t o = (size_t)(cc.pal_line * 16 + i) * 2;
            const uint16_t v =
                (uint16_t)(fv.scene_cram[o] | (fv.scene_cram[o + 1] << 8));
            live[0] += (v) & 7;
            live[1] += (v >> 3) & 7;
            live[2] += (v >> 6) & 7;
            ++tn;
          }
          uint8_t q[3];
          bool neutral = true;
          for (int c2 = 0; c2 < 3; ++c2) {
            const double l255 =
                live[c2] * 255.0 / ((double)(tn ? tn : 1) * 7.0);
            const double t =
                l255 / (double)(cc.ref_rgb[c2] ? cc.ref_rgb[c2] : 1);
            const double qq = t * 64.0 + 0.5;
            q[c2] = (uint8_t)(qq < 0.0 ? 0.0 : qq > 255.0 ? 255.0 : qq);
            if (q[c2] != 64)
              neutral = false;
          }
          if (!neutral) {
            tintq.assign(strip.size() * 3, 64);
            for (size_t k = 0; k < strip.size(); ++k) {
              tintq[k * 3 + 0] = q[0];
              tintq[k * 3 + 1] = q[1];
              tintq[k * 3 + 2] = q[2];
            }
            tp = tintq.data();
          }
        }
        impl_->sprite_.draw(ctx, cmd, impl_->target_.image(), strip.data(),
                            (uint32_t)strip.size(), pack,
                            logical_w ? logical_w : Impl::kEmuW,
                            impl_->emu_h_ ? impl_->emu_h_ : Impl::kEmuH,
                            nullptr, tp, nullptr, ap, cc.blend);
        if (impl_->layer_row_ < impl_->layer_rows_.size())
          impl_->layer_rows_[impl_->layer_row_].drawn = true;
      }
      break;
    }
    }
  };
  impl_->layer_rows_.reserve(stack.layers().size());
  for (size_t li = 0; li < stack.layers().size(); ++li) {
    const AytherLayer &L = stack.layers()[li];
    ro::LayerView row;
    row.kind = layer_kind_name(L.kind);
    row.name = L.name;
    row.stack_index = static_cast<uint32_t>(li);
    row.visible = L.visible;
    row.overlay = L.kind == AytherLayerKind::Custom;
    row.gated = row.overlay && L.content.gated();
    impl_->layer_rows_.push_back(row);
    impl_->layer_row_ = li;
    draw_layer(L);
  }

  // Spec 002 (DI-17, RF-10.1): raster writes in mid-screen left these bands
  // of lines drawn with another VDP state. There the frame is the core's
  // image — its originals, never one next to its replacement. The sprite
  // replacements that touch a band were not drawn (band_drop above).
  if (fv.raster_band_count > 0 && !compose_bands &&
      impl_->emu_tex_.is_ready() && impl_->emu_h_ > 0) {
    const uint32_t src_w =
        impl_->emu_w_ ? impl_->emu_w_ : impl_->emu_tex_.width();
    const int32_t bx = static_cast<int32_t>(wide_dx + 0.5f);
    const int32_t bw =
        logical_w
            ? static_cast<int32_t>(static_cast<float>(src_w) * scene_sx + 0.5f)
            : static_cast<int32_t>(canvas.width);
    const uint32_t bands = (std::min)(uint32_t{fv.raster_band_count}, 16U);
    std::array<session::LineBand, 16> line_bands{};
    for (uint32_t k = 0; k < bands; ++k)
      line_bands[k] = {fv.raster_bands[k][0], fv.raster_bands[k][1]};
    const std::span<const session::LineBand> band_list{line_bands.data(),
                                                       bands};

    // Spec 002 (DI-20): the previous composed frame is the faithful picture
    // of the band pixels the core drew as in it — when it is frame k-1, was
    // composed whole, has the same geometry, and no sprite of either frame
    // crosses the band (the previous HD may hold a sprite the core moved).
    session::BandCarry carry;
    const std::int32_t bpp = fb_bytes_per_pixel(fv.fb_format);
    if (impl_->prev_valid_ && hd_on && fv.fb_pixels &&
        fv.frame_index == impl_->prev_frame_ + 1 &&
        impl_->prev_fb_w_ == static_cast<std::int32_t>(fv.fb_width) &&
        impl_->prev_fb_h_ == static_cast<std::int32_t>(fv.fb_height) &&
        impl_->prev_fb_bpp_ == bpp) {
      std::vector<std::uint8_t> &now_rows = impl_->scratch_->band_rows;
      mark_sprite_rows(fv, now_rows);
      bool crossed = false;
      for (const session::LineBand &b : band_list)
        for (std::int32_t y = (std::max)(b.y0, 0);
             !crossed && y < (std::min)(b.y1, impl_->prev_fb_h_); ++y)
          crossed = now_rows[static_cast<std::size_t>(y)] != 0 ||
                    impl_->prev_sprite_rows_[static_cast<std::size_t>(y)] != 0;
      if (!crossed)
        carry = session::band_carry(
            {impl_->prev_fb_.data(), impl_->prev_fb_w_, impl_->prev_fb_h_,
             static_cast<std::size_t>(impl_->prev_fb_w_) * bpp, bpp},
            {static_cast<const std::uint8_t *>(fv.fb_pixels),
             static_cast<std::int32_t>(fv.fb_width),
             static_cast<std::int32_t>(fv.fb_height),
             static_cast<std::size_t>(fv.fb_pitch), bpp},
            band_list);
    }

    const auto dst_x = [&](std::int32_t x) {
      return bx + static_cast<int32_t>(static_cast<float>(x) * scene_sx + 0.5f);
    };
    const auto dst_y = [&](std::int32_t y) {
      return static_cast<int32_t>(static_cast<float>(y) * scene_sy + 0.5f);
    };
    auto &core_rows = impl_->scratch_->band_core_blits;
    auto &prev_rows = impl_->scratch_->band_prev_blits;
    core_rows.clear();
    prev_rows.clear();
    const auto blit = [](std::int32_t sx0, std::int32_t sy0, std::int32_t sx1,
                         std::int32_t sy1, std::int32_t dx0, std::int32_t dy0,
                         std::int32_t dx1, std::int32_t dy1) {
      VkImageBlit r{};
      r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      r.srcOffsets[0] = {sx0, sy0, 0};
      r.srcOffsets[1] = {sx1, sy1, 1};
      r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      r.dstOffsets[0] = {dx0, dy0, 0};
      r.dstOffsets[1] = {dx1, dy1, 1};
      return r;
    };
    if (carry.usable) {
      for (uint32_t i = 0; i < carry.count; ++i) {
        const session::CarryRun &run = carry.runs[i];
        const std::int32_t x0 = dst_x(run.x0);
        const std::int32_t x1 = dst_x(run.x1);
        const std::int32_t y0 = dst_y(run.y);
        const std::int32_t y1 = dst_y(run.y + 1);
        if (x1 <= x0 || y1 <= y0)
          continue;
        if (run.from_previous)
          prev_rows.push_back(blit(x0, y0, x1, y1, x0, y0, x1, y1));
        else
          core_rows.push_back(
              blit(run.x0, run.y, run.x1, run.y + 1, x0, y0, x1, y1));
      }
    } else {
      for (const session::LineBand &b : band_list) {
        const int32_t y0 = b.y0;
        const int32_t y1 =
            (std::min)(b.y1, static_cast<int32_t>(impl_->emu_h_));
        if (y1 <= y0)
          continue;
        core_rows.push_back(blit(0, y0, static_cast<int32_t>(src_w), y1, bx,
                                 dst_y(y0), bx + bw, dst_y(y1)));
      }
    }
    for (const VkImageBlit &r : prev_rows)
      vkCmdBlitImage(
          cmd, impl_->prev_target_.image(),
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->target_.image(),
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, VK_FILTER_NEAREST);
    blit_tex(cmd, impl_->emu_tex_, impl_->target_.image(), core_rows.data(),
             static_cast<uint32_t>(core_rows.size()), VK_FILTER_NEAREST);
  }

  // Spec 002 (DI-20): keep this frame for the bands of the next one. Only a
  // frame composed whole (no band, no whole-frame fallback) is a faithful
  // HD picture to carry.
  impl_->prev_valid_ = false;
  if (impl_->prev_target_ok_ && hd_on && fv.fb_pixels &&
      (fv.raster_band_count == 0 || compose_bands) && fv.fb_width > 0 &&
      fv.fb_height > 0) {
    const std::int32_t bpp = fb_bytes_per_pixel(fv.fb_format);
    const std::size_t row = static_cast<std::size_t>(fv.fb_width) * bpp;
    impl_->prev_fb_.resize(row * fv.fb_height);
    const auto *src = static_cast<const std::uint8_t *>(fv.fb_pixels);
    for (uint32_t y = 0; y < fv.fb_height; ++y)
      std::memcpy(impl_->prev_fb_.data() + row * y,
                  src + static_cast<std::size_t>(fv.fb_pitch) * y, row);
    impl_->prev_fb_w_ = static_cast<std::int32_t>(fv.fb_width);
    impl_->prev_fb_h_ = static_cast<std::int32_t>(fv.fb_height);
    impl_->prev_fb_bpp_ = bpp;
    mark_sprite_rows(fv, impl_->prev_sprite_rows_);
    image_barrier(
        cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    image_barrier(cmd, impl_->prev_target_.image(), VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {canvas.width, canvas.height, 1};
    vkCmdCopyImage(cmd, impl_->target_.image(),
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   impl_->prev_target_.image(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    image_barrier(
        cmd, impl_->prev_target_.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    image_barrier(
        cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT);
    impl_->prev_frame_ = fv.frame_index;
    impl_->prev_valid_ = true;
  }

  // Spec 002 (C3): texture state of every sprite sub, once its draws are
  // recorded — the same cache key (path + flip) the draws used.
  for (uint32_t si = 0; si < impl_->draw_rows_.size(); ++si) {
    const char *const asset = fv.sprite_subs[si].asset_path;
    if (asset == nullptr)
      continue; // no asset: never drawn, its row stays discarded
    const uint8_t flip =
        fv.sprite_sub_flips ? (uint8_t)(fv.sprite_sub_flips[si] & 3) : 0;
    switch (impl_->sprite_.texture_state(asset, flip)) {
    case VkSprite::TexState::Ready:
      impl_->draw_rows_[si].texture = ro::TextureState::ready;
      break;
    case VkSprite::TexState::Failed:
      impl_->draw_rows_[si].texture = ro::TextureState::failed;
      break;
    default:
      impl_->draw_rows_[si].texture = ro::TextureState::pending;
      break;
    }
  }

  // 5. Offscreen TRANSFER_DST -> SHADER_READ_ONLY: the frontend samples it
  //    (CRT post-process, or the Lab viewport in R3.3) or blits it to the
  //    swapchain (blit_to_swapchain transitions SHADER_READ -> TRANSFER_SRC).
  image_barrier(
      cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

void AytherRenderer::copy_target_to_buffer(VkCommandBuffer cmd, VkBuffer dst) {
  // Readback del export MP4: el offscreen quedó SHADER_READ_ONLY tras
  // render() — barrera a TRANSFER_SRC, copia tightly-packed BGRA al buffer
  // host-visible del caller, y de vuelta a SHADER_READ_ONLY (el viewport del
  // Lab puede seguir sampleándolo mientras dura el export).
  const VkExtent2D e = impl_->target_.extent();
  image_barrier(
      cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
      VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT);
  VkBufferImageCopy r{};
  r.bufferOffset = 0;
  r.bufferRowLength = 0; // 0 = tightly packed (== width)
  r.bufferImageHeight = 0;
  r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.imageOffset = {0, 0, 0};
  r.imageExtent = {e.width, e.height, 1};
  vkCmdCopyImageToBuffer(cmd, impl_->target_.image(),
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, 1, &r);
  image_barrier(
      cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

// ---------------------------------------------------------------------------
// : captura de comparación — una COPIA del offscreen para el A/B.
//
// El offscreen quedó SHADER_READ_ONLY tras render(). Se lo pasa a TRANSFER_SRC,
// la copia a TRANSFER_DST, se copia imagen a imagen (mismo formato y extent,
// sin conversión ni escalado) y las dos vuelven a SHADER_READ_ONLY: el viewport
// puede samplear las dos en el mismo frame de UI, que es todo el punto.
// ---------------------------------------------------------------------------
bool AytherRenderer::capture_compare(
    const ayther::engine::VulkanContextView &ctx, VkCommandBuffer cmd) {
  if (!impl_->target_.is_ready())
    return false;
  const VkExtent2D e = impl_->target_.extent();
  // Lazy + resize: el canvas cambia con el zoom y con el tier de export.
  if (!impl_->compare_.is_ready() ||
      impl_->compare_.extent().width != e.width ||
      impl_->compare_.extent().height != e.height) {
    if (impl_->compare_.is_ready())
      impl_->compare_.shutdown(ctx);
    if (!impl_->compare_.init(ctx, e.width, e.height, impl_->target_.format()))
      return false;
  }
  image_barrier(
      cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
      VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT);
  // La copia recién creada está en UNDEFINED; una ya usada, en
  // SHADER_READ_ONLY. Descartar el contenido viejo es correcto: se la va a
  // sobrescribir entera.
  image_barrier(cmd, impl_->compare_.image(), VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
  VkImageCopy r{};
  r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.extent = {e.width, e.height, 1};
  vkCmdCopyImage(cmd, impl_->target_.image(),
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->compare_.image(),
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
  image_barrier(
      cmd, impl_->target_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  image_barrier(
      cmd, impl_->compare_.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  return true;
}

void AytherRenderer::compare_release(
    const ayther::engine::VulkanContextView &ctx) {
  if (impl_->compare_.is_ready())
    impl_->compare_.shutdown(ctx);
}

// ---------------------------------------------------------------------------
// Readback del export MP4 — recursos propios (no se ata al present).
// ---------------------------------------------------------------------------
bool AytherRenderer::readback_init(
    const ayther::engine::VulkanContextView &ctx) {
  readback_shutdown(ctx);
  const VkExtent2D e = impl_->target_.extent();

  VkCommandPoolCreateInfo pi{};
  pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
             VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pi.queueFamilyIndex = ctx.graphics_family();
  if (vkCreateCommandPool(ctx.device(), &pi, nullptr, &impl_->rb_pool_) !=
      VK_SUCCESS)
    return false;
  VkCommandBufferAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = impl_->rb_pool_;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(ctx.device(), &ai, &impl_->rb_cmd_) !=
      VK_SUCCESS) {
    readback_shutdown(ctx);
    return false;
  }
  VkFenceCreateInfo fi{};
  fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  if (vkCreateFence(ctx.device(), &fi, nullptr, &impl_->rb_fence_) !=
      VK_SUCCESS) {
    readback_shutdown(ctx);
    return false;
  }
  // Buffer host-visible con mapeo persistente — molde del staging de
  // VkTexture::init, pero HOST_ACCESS_RANDOM (la CPU LEE) y TRANSFER_DST.
  VkBufferCreateInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bi.size = static_cast<VkDeviceSize>(e.width) * e.height * 4;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo aci{};
  aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
              VMA_ALLOCATION_CREATE_MAPPED_BIT;
  aci.usage = VMA_MEMORY_USAGE_AUTO;
  VmaAllocationInfo info{};
  if (vmaCreateBuffer(ctx.allocator(), &bi, &aci, &impl_->rb_buf_,
                      &impl_->rb_alloc_, &info) != VK_SUCCESS) {
    ayther::log::write(ayther::log::Severity::Error, "renderer",
                       "readback_buffer_x_failed",
                       "readback buffer (%ux%u) failed", e.width, e.height);
    readback_shutdown(ctx);
    return false;
  }
  impl_->rb_map_ = info.pMappedData;
  ayther::log::write(ayther::log::Severity::Info, "renderer",
                     "readback_listo_x_mb", "readback listo %ux%u (%zu MB)",
                     e.width, e.height, static_cast<size_t>(bi.size) >> 20);
  return impl_->rb_map_ != nullptr;
}

const uint8_t *
AytherRenderer::export_frame(const ayther::engine::VulkanContextView &ctx,
                             const FrameView &fv, ayther::engine::PackView pack,
                             bool hd_on, const AytherLayerStack *layers,
                             uint8_t vdp_mask) {
  if (!impl_->rb_map_)
    return nullptr;
  vkResetCommandBuffer(impl_->rb_cmd_, 0);
  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vkBeginCommandBuffer(impl_->rb_cmd_, &bi) != VK_SUCCESS)
    return nullptr;
  render(ctx, impl_->rb_cmd_, fv, pack, hd_on, layers, vdp_mask);
  copy_target_to_buffer(impl_->rb_cmd_, impl_->rb_buf_);
  vkEndCommandBuffer(impl_->rb_cmd_);

  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &impl_->rb_cmd_;
  if (vkQueueSubmit(ctx.graphics_queue(), 1, &si, impl_->rb_fence_) !=
      VK_SUCCESS)
    return nullptr;
  vkWaitForFences(ctx.device(), 1, &impl_->rb_fence_, VK_TRUE, UINT64_MAX);
  vkResetFences(ctx.device(), 1, &impl_->rb_fence_);
  // La memoria puede no ser HOST_COHERENT: invalidar antes de leer.
  vmaInvalidateAllocation(ctx.allocator(), impl_->rb_alloc_, 0, VK_WHOLE_SIZE);
  return static_cast<const uint8_t *>(impl_->rb_map_);
}

const uint8_t *
AytherRenderer::export_elements(const ayther::engine::VulkanContextView &ctx,
                                const ElementScene &scene,
                                ayther::engine::PackView pack, bool hd_on) {
  const VkExtent2D e = impl_->target_.extent();
  if (e.width != scene.width || e.height != scene.height)
    return nullptr;
  const FrameView fv = scene.frame_view();
  return export_frame(ctx, fv, pack, hd_on);
}

const uint8_t *
AytherRenderer::readback_compare(const ayther::engine::VulkanContextView &ctx) {
  if (!impl_->rb_map_ || !impl_->compare_.is_ready())
    return nullptr;
  vkResetCommandBuffer(impl_->rb_cmd_, 0);
  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vkBeginCommandBuffer(impl_->rb_cmd_, &bi) != VK_SUCCESS)
    return nullptr;
  // La copia quedó SHADER_READ_ONLY tras capture_compare: mismo ida y vuelta
  // que copy_target_to_buffer, sobre la otra imagen.
  const VkExtent2D e = impl_->compare_.extent();
  image_barrier(impl_->rb_cmd_, impl_->compare_.image(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
  VkBufferImageCopy r{};
  r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  r.imageExtent = {e.width, e.height, 1};
  vkCmdCopyImageToBuffer(impl_->rb_cmd_, impl_->compare_.image(),
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->rb_buf_,
                         1, &r);
  image_barrier(impl_->rb_cmd_, impl_->compare_.image(),
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  vkEndCommandBuffer(impl_->rb_cmd_);

  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &impl_->rb_cmd_;
  if (vkQueueSubmit(ctx.graphics_queue(), 1, &si, impl_->rb_fence_) !=
      VK_SUCCESS)
    return nullptr;
  vkWaitForFences(ctx.device(), 1, &impl_->rb_fence_, VK_TRUE, UINT64_MAX);
  vkResetFences(ctx.device(), 1, &impl_->rb_fence_);
  vmaInvalidateAllocation(ctx.allocator(), impl_->rb_alloc_, 0, VK_WHOLE_SIZE);
  return static_cast<const uint8_t *>(impl_->rb_map_);
}

/// : captura para el oráculo — graba capture_compare en el cmd de readback
/// y lo submitea. En el Lab la captura viaja en el cmd del frame; acá no hay
/// frame, así que necesita su propio submit.
bool AytherRenderer::capture_compare_now(
    const ayther::engine::VulkanContextView &ctx) {
  if (!impl_->rb_cmd_)
    return false;
  vkResetCommandBuffer(impl_->rb_cmd_, 0);
  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vkBeginCommandBuffer(impl_->rb_cmd_, &bi) != VK_SUCCESS)
    return false;
  const bool ok = capture_compare(ctx, impl_->rb_cmd_);
  vkEndCommandBuffer(impl_->rb_cmd_);
  if (!ok)
    return false;
  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &impl_->rb_cmd_;
  if (vkQueueSubmit(ctx.graphics_queue(), 1, &si, impl_->rb_fence_) !=
      VK_SUCCESS)
    return false;
  vkWaitForFences(ctx.device(), 1, &impl_->rb_fence_, VK_TRUE, UINT64_MAX);
  vkResetFences(ctx.device(), 1, &impl_->rb_fence_);
  return true;
}

void AytherRenderer::readback_shutdown(
    const ayther::engine::VulkanContextView &ctx) {
  if (impl_->rb_buf_ != VK_NULL_HANDLE) {
    vmaDestroyBuffer(ctx.allocator(), impl_->rb_buf_, impl_->rb_alloc_);
    impl_->rb_buf_ = VK_NULL_HANDLE;
    impl_->rb_alloc_ = VK_NULL_HANDLE;
    impl_->rb_map_ = nullptr;
  }
  if (impl_->rb_fence_ != VK_NULL_HANDLE) {
    vkDestroyFence(ctx.device(), impl_->rb_fence_, nullptr);
    impl_->rb_fence_ = VK_NULL_HANDLE;
  }
  if (impl_->rb_pool_ != VK_NULL_HANDLE) { // libera también el cmd alocado
    vkDestroyCommandPool(ctx.device(), impl_->rb_pool_, nullptr);
    impl_->rb_pool_ = VK_NULL_HANDLE;
    impl_->rb_cmd_ = VK_NULL_HANDLE;
  }
}

} // namespace ayther
