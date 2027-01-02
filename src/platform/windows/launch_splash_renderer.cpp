/**
 * @file src/platform/windows/launch_splash_renderer.cpp
 * @brief Draws the launch splash over a captured picture before it is encoded.
 */
#include "launch_splash_renderer.h"

#include "image_convert.h"
#include "src/launch_splash_canvases.h"
#include "src/logging.h"
#include "user_files.h"
#include "utf_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <d2d1.h>
#include <dwrite.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <wincodec.h>

namespace platf::launch_splash_renderer {
  namespace {
    namespace art = ::launch_splash::art;
    using ::launch_splash::art::canvas_t;
    using ::launch_splash::art::image_t;
    using ::launch_splash::canvases_t;

    constexpr UINT maximum_artwork_side = 3840;
    using art::message_size;
    constexpr double hint_size = 0.021;
    constexpr std::uintmax_t maximum_artwork_bytes = 64 * 1024 * 1024;

    // Matches launch_splash_cbuffer in launch_splash_ps.hlsl.
    struct constants_t {
      std::array<float, 4> text_color;
      std::array<float, 2> size;
      std::array<float, 2> spinner_center;
      float spinner_radius;
      float spinner_turn;
      float spinner_opacity;
      float opacity;
      float message_top;
      float message_bottom;
      float white;
      float brightness;
      std::int32_t turns;
      std::array<std::int32_t, 3> padding;
    };

    static_assert(sizeof(constants_t) % 16 == 0);

    winrt::com_ptr<IWICImagingFactory> make_imaging_factory() {
      winrt::com_ptr<IWICImagingFactory> factory;
      if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), factory.put_void()))) {
        BOOST_LOG(warning) << "Launch splash: Windows Imaging is unavailable";
      }
      return factory;
    }

    std::vector<std::uint8_t> read_file(const std::filesystem::path &path) {
      std::error_code ec;
      const auto size = std::filesystem::is_regular_file(path, ec) ? std::filesystem::file_size(path, ec) : 0;
      if (ec || size == 0 || size > maximum_artwork_bytes) {
        return {};
      }
      std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
      std::ifstream file(path, std::ios::binary);
      if (!file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return {};
      }
      return bytes;
    }

    image_t load_image(const std::string &path) {
      if (path.empty()) {
        return {};
      }
      auto image = img::load_image(
        user_files::read(path, [&] {
          return read_file(utf_utils::from_utf8(path));
        }),
        maximum_artwork_side
      );
      if (image.empty()) {
        BOOST_LOG(warning) << "Launch splash: could not read the artwork \"" << path << '"';
      }
      return image;
    }

    struct line_t {
      std::string text;
      double center_y;  // Pixels.
      double size;  // Pixels.
      bool bold;
      float opacity;
    };

    /**
     * @brief Text coverage, one byte per pixel. Lines are centred, shrunk when long and finally cut short.
     */
    std::vector<std::uint8_t> draw_text(IWICImagingFactory *imaging, const int width, const int height, const std::vector<line_t> &lines) {
      std::vector<std::uint8_t> coverage(static_cast<std::size_t>(width) * height);
      winrt::com_ptr<ID2D1Factory> direct2d;
      winrt::com_ptr<IDWriteFactory> directwrite;
      winrt::com_ptr<IWICBitmap> bitmap;
      winrt::com_ptr<ID2D1RenderTarget> target;
      winrt::com_ptr<ID2D1SolidColorBrush> brush;
      const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
      if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, direct2d.put_void())) ||
          FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(directwrite.put_void()))) ||
          FAILED(imaging->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, bitmap.put())) ||
          FAILED(direct2d->CreateWicBitmapRenderTarget(bitmap.get(), properties, target.put())) ||
          FAILED(target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush.put()))) {
        BOOST_LOG(warning) << "Launch splash: could not set up text drawing";
        return coverage;
      }

      target->BeginDraw();
      target->Clear(D2D1::ColorF(0, 0, 0, 0));
      target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
      const auto maximum_width = static_cast<float>(width * 0.8);
      for (const auto &line : lines) {
        const auto text = utf_utils::from_utf8(line.text);
        winrt::com_ptr<IDWriteTextFormat> format;
        winrt::com_ptr<IDWriteTextLayout> layout;
        winrt::com_ptr<IDWriteInlineObject> ellipsis;
        // Windows picks other fonts by itself for alphabets that Segoe UI lacks.
        if (FAILED(directwrite->CreateTextFormat(L"Segoe UI", nullptr, line.bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(line.size), L"", format.put())) ||
            FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
            FAILED(format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)) ||
            FAILED(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER)) ||
            FAILED(directwrite->CreateEllipsisTrimmingSign(format.get(), ellipsis.put()))) {
          continue;
        }
        constexpr DWRITE_TRIMMING trimming {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        const auto box = static_cast<float>(line.size * 2);
        if (FAILED(format->SetTrimming(&trimming, ellipsis.get())) ||
            FAILED(directwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format.get(), maximum_width, box, layout.put()))) {
          continue;
        }
        winrt::com_ptr<IDWriteTextLayout> natural;
        DWRITE_TEXT_METRICS metrics {};
        // Trimmed text reports its trimmed width, so measure in an unlimited box.
        if (SUCCEEDED(directwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format.get(), 1.0e6f, box, natural.put())) &&
            SUCCEEDED(natural->GetMetrics(&metrics)) && metrics.width > maximum_width) {
          const auto size = static_cast<float>(line.size * std::max(0.6, static_cast<double>(maximum_width / metrics.width)));
          layout->SetFontSize(size, {0, static_cast<UINT32>(text.size())});
        }
        brush->SetOpacity(line.opacity);
        target->DrawTextLayout({static_cast<float>(width * 0.1), static_cast<float>(line.center_y) - box / 2}, layout.get(), brush.get());
      }
      std::vector<std::uint8_t> pixels(coverage.size() * 4);
      if (FAILED(target->EndDraw()) || FAILED(bitmap->CopyPixels(nullptr, static_cast<UINT>(width) * 4, static_cast<UINT>(pixels.size()), pixels.data()))) {
        BOOST_LOG(warning) << "Launch splash: could not draw text";
        return coverage;
      }
      for (std::size_t i = 0; i < coverage.size(); ++i) {
        coverage[i] = pixels[i * 4 + 3];
      }
      return coverage;
    }

    canvases_t::artwork_t load_artwork(const ::launch_splash::scene_t &scene) {
      const img::CoInitGuard com;
      canvases_t::artwork_t artwork {scene.source, load_image(scene.source.image_path)};
      for (auto next = scene.source.fallbacks.begin(); artwork.image.empty() && next != scene.source.fallbacks.end(); ++next) {
        artwork.image = load_image(*next);
        artwork.source.chosen_by_user = false;
      }
      return artwork;
    }

    canvas_t make_canvas(const ::launch_splash::scene_t &scene, const canvases_t::artwork_t &artwork, const int width, const int height) {
      const img::CoInitGuard com;
      const auto imaging = make_imaging_factory();
      auto canvas = compose(artwork.source, artwork.image, width, height);
      if (canvas.name_y && imaging) {
        const double size = height * canvas.name_height;
        const int strip = std::min(height, static_cast<int>(std::ceil(size * 2)));
        const int top = std::clamp(static_cast<int>(height * *canvas.name_y) - strip / 2, 0, height - strip);
        const auto coverage = draw_text(imaging.get(), width, strip, {{scene.game, height * *canvas.name_y - top, size * art::name_text_size, true, 1.0f}});
        art::draw_name(canvas, coverage, top, size * art::name_text_size);
      }
      return canvas;
    }

    canvases_t &canvases() {
      static canvases_t canvases {load_artwork, make_canvas};
      return canvases;
    }

    winrt::com_ptr<ID3D11ShaderResourceView> upload(ID3D11Device *device, const void *data, const UINT width, const UINT height, const UINT pitch, const DXGI_FORMAT format) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const D3D11_SUBRESOURCE_DATA contents {data, pitch, 0};
      winrt::com_ptr<ID3D11Texture2D> texture;
      winrt::com_ptr<ID3D11ShaderResourceView> view;
      if (SUCCEEDED(device->CreateTexture2D(&desc, &contents, texture.put()))) {
        device->CreateShaderResourceView(texture.get(), nullptr, view.put());
      }
      return view;
    }
  }  // namespace

  void prepare_canvas(const ::launch_splash::frame_t &frame, const int width, const int height) {
    canvases().prepare(frame.launch, frame.scene, width, height);
  }

  std::shared_ptr<const canvas_t> shared_canvas(const ::launch_splash::frame_t &frame, const int width, const int height) {
    return canvases().get(frame.launch, frame.scene, width, height);
  }

  void free_canvases() {
    canvases().clear();
  }

  ::launch_splash::software::strip_t draw_message(const canvas_t &canvas, const ::launch_splash::frame_t &frame) {
    const int width = canvas.picture.width;
    const int height = canvas.picture.height;
    // Room for the message, the hint below it and the glow around them and the spinner.
    const double glow = canvas.glow ? message_size * art::glow_reach : 0;
    const int top = std::clamp(static_cast<int>(height * ((canvas.glow ? std::min(canvas.message_y, canvas.spinner_y - canvas.spinner_radius) : canvas.message_y) - std::max(glow, 0.045))), 0, height - 1);
    const int bottom = std::clamp(static_cast<int>(height * (canvas.message_y + 0.08 + glow)), top + 1, height);
    const double center = height * canvas.message_y - top;
    // The message stays in place when a hint appears.
    std::vector<line_t> lines {{frame.message, center, height * message_size, false, 0.88f}};
    if (!frame.hint.empty()) {
      lines.push_back({frame.hint, center + height * 0.045, height * hint_size, false, 0.67f});
    }
    const img::CoInitGuard com;
    const auto imaging = make_imaging_factory();
    ::launch_splash::software::strip_t strip {top, bottom - top, {}};
    if (imaging) {
      strip.coverage = draw_text(imaging.get(), width, strip.height, lines);
    } else {
      strip.coverage.resize(static_cast<std::size_t>(width) * strip.height);
    }
    add_glow(strip, canvas, height * message_size);
    return strip;
  }

  bool renderer_t::remember(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11ShaderResourceView *captured) {
    winrt::com_ptr<ID3D11Resource> resource;
    captured->GetResource(resource.put());
    const auto texture = resource.try_as<ID3D11Texture2D>();
    if (!texture) {
      return false;
    }
    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    const surface_t surface {desc.Width, desc.Height, desc.Format};
    if (!captured_view_ || surface != captured_surface_) {
      captured_ = nullptr;
      captured_view_ = nullptr;
      captured_surface_ = surface;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags = 0;
      desc.MiscFlags = 0;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, captured_.put())) ||
          FAILED(device->CreateShaderResourceView(captured_.get(), nullptr, captured_view_.put()))) {
        return false;
      }
    }
    context->CopySubresourceRegion(captured_.get(), 0, 0, 0, 0, texture.get(), 0, nullptr);
    return true;
  }

  bool renderer_t::prepare_message(ID3D11Device *device, const ::launch_splash::frame_t &frame) {
    const auto key = frame.message + '\n' + frame.hint;
    if (message_view_ && message_ == key) {
      return true;
    }
    const auto strip = draw_message(*canvas_, frame);
    // Red is the text, green its glow and blue the spinner's glow.
    std::vector<std::uint8_t> pixels(strip.coverage.size() * 4);
    for (std::size_t i = 0; i < strip.coverage.size(); ++i) {
      pixels[i * 4] = strip.coverage[i];
      if (!strip.glow.empty()) {
        pixels[i * 4 + 1] = strip.glow[i];
        pixels[i * 4 + 2] = strip.spinner_glow[i];
      }
    }
    message_view_ = upload(device, pixels.data(), width_, strip.height, width_ * 4, DXGI_FORMAT_R8G8B8A8_UNORM);
    message_ = key;
    message_top_ = static_cast<double>(strip.top) / height_;
    message_bottom_ = static_cast<double>(strip.top + strip.height) / height_;
    return static_cast<bool>(message_view_);
  }

  bool renderer_t::prepare(ID3D11Device *device, ID3DBlob *vertex_shader, ID3DBlob *pixel_shader, const ::launch_splash::frame_t &frame, const surface_t &surface, const int turns) {
    if (!constants_) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = sizeof(constants_t);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (FAILED(device->CreateVertexShader(vertex_shader->GetBufferPointer(), vertex_shader->GetBufferSize(), nullptr, vertex_shader_.put())) ||
          FAILED(device->CreatePixelShader(pixel_shader->GetBufferPointer(), pixel_shader->GetBufferSize(), nullptr, pixel_shader_.put())) ||
          FAILED(device->CreateBuffer(&desc, nullptr, constants_.put()))) {
        return false;
      }
    }
    if (!output_view_ || output_surface_ != surface) {
      output_ = nullptr;
      output_target_ = nullptr;
      output_view_ = nullptr;
      output_surface_ = surface;
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = surface.width;
      desc.Height = surface.height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = surface.format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, output_.put())) ||
          FAILED(device->CreateRenderTargetView(output_.get(), nullptr, output_target_.put())) ||
          FAILED(device->CreateShaderResourceView(output_.get(), nullptr, output_view_.put()))) {
        return false;
      }
    }
    const bool sideways = turns % 2 != 0;
    const auto width = static_cast<int>(sideways ? surface.height : surface.width);
    const auto height = static_cast<int>(sideways ? surface.width : surface.height);
    return prepare_artwork(device, frame, width, height);
  }

  bool renderer_t::prepare_artwork(ID3D11Device *device, const ::launch_splash::frame_t &frame, const int width, const int height) {
    if (!picture_view_ || launch_ != frame.launch || width_ != width || height_ != height) {
      width_ = width;
      height_ = height;
      launch_ = frame.launch;
      message_view_ = nullptr;
      canvas_ = shared_canvas(frame, width, height);
      picture_view_ = upload(device, canvas_->picture.bgra.data(), width, height, width * 4, DXGI_FORMAT_B8G8R8A8_UNORM);
      if (!picture_view_) {
        return false;
      }
    }
    return prepare_message(device, frame);
  }

  ID3D11ShaderResourceView *renderer_t::draw(ID3D11Device *device, ID3D11DeviceContext *context, ID3DBlob *vertex_shader, ID3DBlob *pixel_shader, const ::launch_splash::frame_t &frame, ID3D11ShaderResourceView *captured, const surface_t &surface, const int turns, const float white) {
    if (failed_ || !vertex_shader || !pixel_shader) {
      return nullptr;
    }
    if (surface.width == 0 || surface.height == 0 || !prepare(device, vertex_shader, pixel_shader, frame, surface, turns)) {
      failed_ = true;
      BOOST_LOG(warning) << "Launch splash: cannot draw on " << surface.width << 'x' << surface.height << " in format " << static_cast<int>(surface.format);
      return nullptr;
    }

    const auto width = static_cast<float>(width_);
    const auto height = static_cast<float>(height_);
    const float text = static_cast<float>(art::text_value(*canvas_)) / 255.0f;
    const constants_t constants {
      .text_color = {text, text, text, 1.0f},
      .size = {width, height},
      .spinner_center = {width / 2, height * static_cast<float>(canvas_->spinner_y)},
      .spinner_radius = height * static_cast<float>(canvas_->spinner_radius),
      .spinner_turn = frame.spinner_turn,
      .spinner_opacity = frame.spinner_opacity,
      .opacity = frame.opacity,
      .message_top = static_cast<float>(message_top_),
      .message_bottom = static_cast<float>(message_bottom_),
      .white = surface.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? white : 0.0f,
      .brightness = frame.brightness,
      .turns = turns,
      .padding = {},
    };
    context->UpdateSubresource(constants_.get(), 0, nullptr, &constants, 0, 0);

    // An unbound texture reads as black.
    std::array<ID3D11ShaderResourceView *, 3> resources {captured, picture_view_.get(), message_view_.get()};
    ID3D11RenderTargetView *target = output_target_.get();
    ID3D11Buffer *buffer = constants_.get();
    const D3D11_VIEWPORT viewport {0, 0, static_cast<float>(surface.width), static_cast<float>(surface.height), 0, 1};
    context->OMSetRenderTargets(1, &target, nullptr);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex_shader_.get(), nullptr, 0);
    context->PSSetShader(pixel_shader_.get(), nullptr, 0);
    context->PSSetConstantBuffers(2, 1, &buffer);
    context->PSSetShaderResources(0, static_cast<UINT>(resources.size()), resources.data());
    context->Draw(3, 0);
    resources = {};
    context->PSSetShaderResources(0, static_cast<UINT>(resources.size()), resources.data());
    context->OMSetRenderTargets(0, nullptr, nullptr);
    return output_view_.get();
  }
}  // namespace platf::launch_splash_renderer
