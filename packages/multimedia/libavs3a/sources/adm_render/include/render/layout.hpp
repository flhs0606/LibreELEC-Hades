#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "common_types.hpp"
#include "export.hpp"
#include "screen.hpp"

namespace render {

  /** @brief 用名称、实际和标称位置、允许的方位角和仰角范围以及lfe标志表示通道。
   */
  class RENDER_EXPORT Channel {
   public:
    Channel() = default;
    /**
     * @param name 通道命名
     * @param polarPosition  真实扬声器位置参数（球形坐标）
     * @param polarPositionNominal 标称扬声器位置参数，默认为球形坐标位置
     * @param azimuthRange
     *     方位角范围（度）参数；允许范围解释为从方位角[0]开始，
     *     逆时针移动到方位角[1]；默认为polar_nominal_position的方位角
     * @param elevationRange
     *     仰角范围（度）参数；允许的范围被解释为从（elevationRange.first）开始，
     *     向上移动到（elevationRange.second）默认为polar_nominal_position的仰角。
     * @param isLfe 指示LFE通道的标志参数
     */
    Channel(
        const std::string& name, PolarPosition polarPosition,
        std::optional<PolarPosition> polarPositionNominal = std::nullopt,
        std::optional<std::pair<double, double>> azimuthRange = std::nullopt,
        std::optional<std::pair<double, double>> elevationRange = std::nullopt,
        bool isLfe = false);

    std::string name() const;
    PolarPosition polarPosition() const;
    PolarPosition polarPositionNominal() const;
    std::pair<double, double> azimuthRange() const;
    std::pair<double, double> elevationRange() const;
    bool isLfe() const;

    void name(const std::string& name);
    void polarPosition(PolarPosition polarPosition);
    void polarPositionNominal(
        const std::optional<PolarPosition>& polarPositionNominal);
    void azimuthRange(
        const std::optional<std::pair<double, double>>& azimuthRange);
    void elevationRange(
        const std::optional<std::pair<double, double>>& elevationRange);
    void isLfe(bool isLfe);

    void checkPosition(std::function<void(const std::string&)> callback) const;

   private:
    std::string _name;
    PolarPosition _polarPosition;
    std::optional<PolarPosition> _polarPositionNominal;
    std::optional<std::pair<double, double>> _azimuthRange;
    std::optional<std::pair<double, double>> _elevationRange;
    bool _isLfe;
  };

  /** @brief 扬声器布局的表示，带有名称和通道列表。
   */
  class RENDER_EXPORT Layout {
   public:
    Layout(std::string name = "",
           std::vector<Channel> channels = std::vector<Channel>(),
           std::optional<Screen> screen = std::nullopt);

    std::string name() const;
    std::vector<Channel>& channels();
    std::vector<Channel> channels() const;
    std::optional<Screen> screen() const;

    void name(std::string name);
    void screen(std::optional<Screen> screen);
    Layout withoutLfe() const;
    std::vector<bool> isLfe() const;
    std::vector<std::string> channelNames() const;
    void checkPositions(std::function<void(const std::string&)> callback) const;
    Channel channelWithName(const std::string& name) const;
    std::optional<int> indexForName(const std::string& name) const;
    std::vector<PolarPosition> positions() const;
    std::vector<PolarPosition> nominalPositions() const;

   private:
    std::string _name;
    std::vector<Channel> _channels;
    std::optional<Screen> _screen;
  };

}  // namespace render
