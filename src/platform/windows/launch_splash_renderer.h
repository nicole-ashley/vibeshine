/**
 * @file src/platform/windows/launch_splash_renderer.h
 * @brief Draws the launch splash over a captured picture before it is encoded.
 */
#pragma once

#include "src/launch_splash_software.h"

#include <cstdint>
#include <memory>
#include <string>

// winsock2.h must come before anything that includes windows.h
// clang-format off
#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <winrt/base.h>
// clang-format on

namespace platf::launch_splash_renderer {
  /**
   * @brief How many quarter turns a display is rotated, 0 to 3.
   */
  constexpr int display_turns(const DXGI_MODE_ROTATION rotation) {
    return rotation == DXGI_MODE_ROTATION_UNSPECIFIED ? 0 : static_cast<int>(rotation) - 1;
  }

  /**
   * @brief Start on the picture in the background, in the size that the stream will probably have.
   */
  void prepare_canvas(const ::launch_splash::frame_t &frame, int width, int height);

  /**
   * @brief Free the finished pictures once the application has ended. Encoders keep the ones they still draw.
   *
   * They stay until then because the closing splash must not wait for them.
   */
  void free_canvases();

  /**
   * @brief The finished picture without message and spinner. Shared: clients and rebuilt encoders often need the same one.
   */
  std::shared_ptr<const ::launch_splash::art::canvas_t> shared_canvas(const ::launch_splash::frame_t &frame, int width, int height);

  /**
   * @brief The frame's message and hint, where they belong on the canvas.
   */
  ::launch_splash::software::strip_t draw_message(const ::launch_splash::art::canvas_t &canvas, const ::launch_splash::frame_t &frame);

  /**
   * @brief One per encoder. Not thread safe: use it on the thread that owns the device context.
   *
   * Changes the render target, viewport, shaders, pixel shader resources 0-2 and pixel shader
   * constant buffer 2. Expects a linear clamping sampler in slot 0 and blending to be off.
   */
  class renderer_t {
  public:
    struct surface_t {
      UINT width {0};
      UINT height {0};
      DXGI_FORMAT format {DXGI_FORMAT_UNKNOWN};

      bool operator==(const surface_t &) const = default;
    };

    /**
     * @brief Keep a copy of the captured picture, for frames that have to be drawn without a new one.
     */
    bool remember(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11ShaderResourceView *captured);

    /**
     * @brief The remembered picture, or null.
     */
    [[nodiscard]] ID3D11ShaderResourceView *remembered() const {
      return captured_view_.get();
    }

    [[nodiscard]] const surface_t &remembered_surface() const {
      return captured_surface_;
    }

    /**
     * @brief Get everything ready that takes long, so that `draw` does not have to wait for it.
     * @param width Width of the upright display.
     * @param height Height of the upright display.
     */
    bool prepare_artwork(ID3D11Device *device, const ::launch_splash::frame_t &frame, int width, int height);

    /**
     * @brief Draw the splash.
     * @param captured What the splash fades to, or null for black.
     * @param surface What to draw on, as the display is captured.
     * @param turns How many quarter turns the display is rotated, 0 to 3.
     * @param white scRGB value of white for floating-point surfaces.
     * @return A picture in `surface`'s size and format, or null when drawing is impossible.
     */
    ID3D11ShaderResourceView *draw(ID3D11Device *device, ID3D11DeviceContext *context, ID3DBlob *vertex_shader, ID3DBlob *pixel_shader, const ::launch_splash::frame_t &frame, ID3D11ShaderResourceView *captured, const surface_t &surface, int turns, float white);

    /**
     * @brief Free everything. The next splash starts from scratch.
     */
    void release() {
      *this = {};
    }

  private:
    bool prepare(ID3D11Device *device, ID3DBlob *vertex_shader, ID3DBlob *pixel_shader, const ::launch_splash::frame_t &frame, const surface_t &surface, int turns);
    bool prepare_message(ID3D11Device *device, const ::launch_splash::frame_t &frame);

    winrt::com_ptr<ID3D11VertexShader> vertex_shader_;
    winrt::com_ptr<ID3D11PixelShader> pixel_shader_;
    winrt::com_ptr<ID3D11Buffer> constants_;

    winrt::com_ptr<ID3D11Texture2D> output_;
    winrt::com_ptr<ID3D11RenderTargetView> output_target_;
    winrt::com_ptr<ID3D11ShaderResourceView> output_view_;
    surface_t output_surface_;

    winrt::com_ptr<ID3D11Texture2D> captured_;
    winrt::com_ptr<ID3D11ShaderResourceView> captured_view_;
    surface_t captured_surface_;

    // The upright size.
    int width_ {0};
    int height_ {0};
    std::uint64_t launch_ {0};
    std::shared_ptr<const ::launch_splash::art::canvas_t> canvas_;
    winrt::com_ptr<ID3D11ShaderResourceView> picture_view_;

    std::string message_;
    double message_top_ {0};
    double message_bottom_ {1};
    winrt::com_ptr<ID3D11ShaderResourceView> message_view_;

    bool failed_ {false};
  };
}  // namespace platf::launch_splash_renderer
