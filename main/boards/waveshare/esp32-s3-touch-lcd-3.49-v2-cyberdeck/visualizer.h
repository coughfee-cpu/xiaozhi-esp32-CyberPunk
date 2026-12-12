#ifndef CYBERDECK_VISUALIZER_H
#define CYBERDECK_VISUALIZER_H

#include <cstdint>

// Procedural music visualizers for the MP3 tab, drawn straight into an RGB565
// buffer (kWidth x kHeight, held in PSRAM by the caller). All three react to
// the playback level and 8 spectrum bands supplied each frame.
//   DRIVE  - synthwave road: striped sun, horizon EQ bars, perspective grid,
//            rear view of a neon sports car with tail-light trails
//   MATRIX - falling hex / katakana rain, heads pulse with the beat
//   CITY   - parallax skyline with lit windows, neon signs, flying traffic and
//            rooftop EQ towers
class Visualizer {
public:
    enum class Mode : uint8_t { kDrive = 0, kMatrix, kCity, kCount };
    static constexpr int kWidth = 200;
    static constexpr int kHeight = 100;
    static constexpr int kBands = 8;

    static const char* ModeName(Mode mode);

    // level: 0..255 overall loudness; bands: kBands values 0..255 (low -> high).
    // dt_ms: time since the previous frame.
    void Render(uint16_t* buf, Mode mode, uint8_t level, const uint8_t* bands, uint32_t dt_ms);

private:
    void RenderDrive(uint16_t* buf, uint8_t level, const uint8_t* bands);
    void RenderMatrix(uint16_t* buf, uint8_t level, const uint8_t* bands);
    void RenderCity(uint16_t* buf, uint8_t level, const uint8_t* bands);

    uint32_t t_ms_ = 0;        // animation clock
    float dt_s_ = 0.066f;      // last frame time in seconds
    float road_phase_ = 0.0f;  // DRIVE grid scroll
    float city_x_ = 0.0f;      // CITY camera position
    float beat_ = 0.0f;        // smoothed level 0..1
    uint8_t peak_[kBands] = {};

    // MATRIX column state
    static constexpr int kCols = kWidth / 8;
    float head_[kCols] = {};
    float speed_[kCols] = {};
    uint8_t length_[kCols] = {};
    bool matrix_init_ = false;

    // CITY traffic
    static constexpr int kCars = 6;
    float car_x_[kCars] = {};
    bool city_init_ = false;
};

#endif  // CYBERDECK_VISUALIZER_H
