#ifndef SOUND_DIRECTION_H
#define SOUND_DIRECTION_H

#include <atomic>
#include <cstdint>

/**
 * Estimates which side a sound came from, using the two microphones on the
 * left and right edge of the board.
 *
 * It is a pure side-channel: Feed() is called from the audio task with the same
 * interleaved stereo block that goes to the wake word engine, and it never
 * allocates, blocks, or touches the capture path. The result is handed to the
 * UI task through a single-slot atomic mailbox (Take()), so no lock and no queue
 * is needed and only the most recent event can ever be observed.
 *
 * Only the onset of a sound is measured. A clap or a spoken syllable lasts tens
 * of milliseconds, while reverb inside a 60ms window drags the correlation peak
 * back towards zero lag, so the capture window starts at the detected attack and
 * is 30ms long, the first 10ms of which is discarded as filter warm-up.
 */
class SoundDirection {
public:
    static SoundDirection& GetInstance();

    // Window and filter sizes, exposed so the tuning constants in the .cc file can
    // be written against the same numbers.
    enum { kMaxLag = 6, kWindow = 720, kWarmup = 240, kBiquads = 2 };

    /**
     * Consumes one interleaved stereo block. Safe to call from the audio task
     * only. `frames` is the number of frames (not samples).
     */
    void Feed(const int16_t* interleaved, int frames);

    /**
     * Returns true once per detected event. `dir` is -1 (fully left) to +1
     * (fully right), `level` is 0..1 loudness. Call from the UI task; the event
     * is cleared by reading it.
     */
    bool Take(float& dir, float& level);

    /** Suppresses detection, e.g. while the device is playing its own voice. */
    void SetEnabled(bool on);

    /**
     * Called from the audio task each time a block is written to the speaker.
     * The speaker sits centimetres from the microphones, so its own voice is by
     * far the loudest onset on the board; without this the eyes would turn
     * towards the speaker every time the device says something. Detection stays
     * off until the tail of that block has passed.
     */
    void NotifySpeakerActive(int frames);

private:
    SoundDirection() = default;
    SoundDirection(const SoundDirection&) = delete;
    SoundDirection& operator=(const SoundDirection&) = delete;

    struct BiquadState {
        float z1[kBiquads] = {0, 0};
        float z2[kBiquads] = {0, 0};
    };

    void Analyze();

    // Filled continuously from Feed(), drained from Analyze().
    float win_[2][kWindow] = {};
    int fill_ = 0;
    int cooldown_ = 0;
    bool armed_ = true;
    float prev_rms_ = 0.0f;
    float onset_rms_ = 0.0f;
    BiquadState bq_[2];

    std::atomic<bool> enabled_{true};
    std::atomic<int64_t> quiet_until_us_{0};
    std::atomic<bool> pending_{false};
    std::atomic<float> dir_{0.0f};
    std::atomic<float> level_{0.0f};
};

#endif  // SOUND_DIRECTION_H
