/**
 * @file src/platform/windows/launch_reveal_frames.cpp
 * @brief Small copies of the captured pictures for the watcher of a launch.
 */
#include "launch_reveal_frames.h"

#include "half_float.h"
#include "src/logging.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace platf::launch_reveal {
  using namespace std::chrono_literals;

  namespace {
    constexpr auto frame_interval = 200ms;
    // Pictures are read back at one to two times this width.
    constexpr UINT minimum_picture_width = 128;
    constexpr int detection_width = 64;

    std::atomic_bool g_watching {false};
    std::mutex g_frame_mutex;
    std::shared_ptr<const frame_t> g_frame;

    void submit_frame(std::shared_ptr<const frame_t> frame) {
      std::lock_guard lock(g_frame_mutex);
      g_frame = std::move(frame);
    }

    // Preview-quality conversion only: 200-nit SDR white (2.5 in scRGB) maps to white.
    std::uint8_t scrgb_to_byte(const std::uint16_t half) {
      const float value = std::clamp(dxgi::half_to_float(half) / 2.5f, 0.0f, 1.0f);
      return static_cast<std::uint8_t>(std::lround(std::pow(value, 1.0f / 2.2f) * 255.0f));
    }

    bool read_pixel(const std::uint8_t *row, const UINT x, const DXGI_FORMAT format, std::uint8_t *rgb) {
      switch (format) {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
          rgb[0] = row[x * 4 + 2];
          rgb[1] = row[x * 4 + 1];
          rgb[2] = row[x * 4];
          return true;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
          std::copy_n(row + x * 4, 3, rgb);
          return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
          {
            std::uint32_t packed;
            std::memcpy(&packed, row + x * 4, sizeof(packed));
            rgb[0] = static_cast<std::uint8_t>((packed & 0x3FF) >> 2);
            rgb[1] = static_cast<std::uint8_t>(((packed >> 10) & 0x3FF) >> 2);
            rgb[2] = static_cast<std::uint8_t>(((packed >> 20) & 0x3FF) >> 2);
            return true;
          }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
          {
            std::array<std::uint16_t, 3> halves;
            std::memcpy(halves.data(), row + x * 8, sizeof(halves));
            std::transform(halves.begin(), halves.end(), rgb, scrgb_to_byte);
            return true;
          }
        default:
          return false;
      }
    }

    // Windows are placed that way.
    RECT relative_to_main_display(const RECT &rect) {
      const auto left = GetSystemMetrics(SM_XVIRTUALSCREEN);
      const auto top = GetSystemMetrics(SM_YVIRTUALSCREEN);
      return {rect.left + left, rect.top + top, rect.right + left, rect.bottom + top};
    }
  }  // namespace

  void watch_frames(const bool watching) {
    g_watching = watching;
  }

  std::shared_ptr<const frame_t> newest_frame() {
    std::lock_guard lock(g_frame_mutex);
    return g_frame;
  }

  void forget_frame() {
    submit_frame(nullptr);
  }

  bool frame_tap_t::prepare(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &frame) {
    if (mips_ && source_width_ == frame.Width && source_height_ == frame.Height && format_ == frame.Format) {
      return true;
    }
    mips_ = nullptr;
    mips_view_ = nullptr;
    readback_ = nullptr;
    source_width_ = frame.Width;
    source_height_ = frame.Height;
    format_ = frame.Format;
    level_ = 0;
    while ((frame.Width >> (level_ + 1)) >= minimum_picture_width && (frame.Height >> (level_ + 1)) > 0) {
      ++level_;
    }

    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = frame.Width;
    desc.Height = frame.Height;
    desc.MipLevels = level_ + 1;
    desc.ArraySize = 1;
    desc.Format = frame.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, mips_.put())) ||
        FAILED(device->CreateShaderResourceView(mips_.get(), nullptr, mips_view_.put()))) {
      return false;
    }
    desc.Width = std::max(frame.Width >> level_, 1u);
    desc.Height = std::max(frame.Height >> level_, 1u);
    desc.MipLevels = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, readback_.put()));
  }

  void frame_tap_t::copy(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *frame) {
    copied_ = false;
    if (failed_ || !g_watching.load(std::memory_order_relaxed) || !device || !context || !frame) {
      return;
    }
    D3D11_TEXTURE2D_DESC desc {};
    frame->GetDesc(&desc);
    if (!prepare(device, desc)) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch reveal: cannot copy captured pictures in format " << desc.Format;
      return;
    }
    context->CopySubresourceRegion(mips_.get(), 0, 0, 0, 0, frame, 0, nullptr);
    copy_time_ = policy::clock::now();
    copied_ = true;
  }

  void frame_tap_t::publish(ID3D11DeviceContext *context, const RECT &display_rect, const int turns) {
    const auto now = policy::clock::now();
    if (!copied_ || now - last_publish_ < frame_interval) {
      return;
    }
    copied_ = false;
    last_publish_ = now;
    if (level_ > 0) {
      context->GenerateMips(mips_view_.get());
    }
    context->CopySubresourceRegion(readback_.get(), 0, 0, 0, 0, mips_.get(), level_, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (FAILED(context->Map(readback_.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch reveal: cannot read captured pictures";
      return;
    }
    auto frame = std::make_shared<frame_t>();
    frame->time = copy_time_;
    frame->display = relative_to_main_display(display_rect);
    policy::picture_t picture;
    picture.width = static_cast<int>(std::max(source_width_ >> level_, 1u));
    picture.height = static_cast<int>(std::max(source_height_ >> level_, 1u));
    picture.rgb.resize(static_cast<std::size_t>(picture.width) * picture.height * 3);
    bool supported = true;
    auto *rgb = picture.rgb.data();
    for (int y = 0; supported && y < picture.height; ++y) {
      const auto *row = static_cast<const std::uint8_t *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
      for (int x = 0; supported && x < picture.width; ++x, rgb += 3) {
        supported = read_pixel(row, static_cast<UINT>(x), format_, rgb);
      }
    }
    context->Unmap(readback_.get(), 0);
    if (!supported) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch reveal: unsupported captured picture format " << format_;
      return;
    }
    frame->cells = policy::shrink(policy::upright(std::move(picture), turns), detection_width);
    submit_frame(std::move(frame));
  }

  bool picture_tap_t::publish(const std::uint8_t *bgra, const int width, const int height, const policy::clock::time_point time, const RECT &display_rect) {
    if (!g_watching.load(std::memory_order_relaxed)) {
      return true;
    }
    const auto now = policy::clock::now();
    if (now - last_publish_ < frame_interval) {
      return false;
    }
    last_publish_ = now;
    policy::picture_t picture;
    picture.width = width;
    picture.height = height;
    picture.rgb.resize(static_cast<std::size_t>(width) * height * 3);
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
      picture.rgb[i * 3] = bgra[i * 4 + 2];
      picture.rgb[i * 3 + 1] = bgra[i * 4 + 1];
      picture.rgb[i * 3 + 2] = bgra[i * 4];
    }
    auto frame = std::make_shared<frame_t>();
    frame->time = time;
    frame->display = relative_to_main_display(display_rect);
    frame->cells = policy::shrink(picture, detection_width);
    submit_frame(std::move(frame));
    return true;
  }
}  // namespace platf::launch_reveal
