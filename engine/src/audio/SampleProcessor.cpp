#include "SampleProcessor.h"

#include <algorithm>
#include <cmath>

void SampleProcessor::removeDCOffset(juce::AudioBuffer<float>& buffer)
{
    const int numSamples  = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    if (numSamples <= 0 || numChannels <= 0) return;

    for (int ch = 0; ch < numChannels; ++ch) {
        float* data = buffer.getWritePointer(ch);
        double sum = 0.0;
        for (int i = 0; i < numSamples; ++i) sum += data[i];
        const float mean = static_cast<float>(sum / static_cast<double>(numSamples));
        if (mean == 0.0f) continue;
        for (int i = 0; i < numSamples; ++i) data[i] -= mean;
    }
}

void SampleProcessor::normalize(juce::AudioBuffer<float>& buffer, float targetPeak)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || buffer.getNumChannels() <= 0) return;

    const float peak = buffer.getMagnitude(0, numSamples);
    if (peak < 1.0e-9f) return;

    const float gain = targetPeak / peak;
    buffer.applyGain(gain);
}

void SampleProcessor::reversePolarity(juce::AudioBuffer<float>& buffer)
{
    buffer.applyGain(-1.0f);
}

void SampleProcessor::reverse(juce::AudioBuffer<float>& buffer)
{
    const int numSamples  = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    for (int ch = 0; ch < numChannels; ++ch) {
        float* data = buffer.getWritePointer(ch);
        std::reverse(data, data + numSamples);
    }
}

void SampleProcessor::applyFlags(juce::AudioBuffer<float>& buffer, const Flags& f)
{
    if (f.dcOffsetRemoved)  removeDCOffset(buffer);
    if (f.normalized)       normalize(buffer);
    if (f.polarityReversed) reversePolarity(buffer);
    if (f.reversed)         reverse(buffer);
}

SampleProcessor::LevelStats SampleProcessor::measureLevels(const juce::AudioBuffer<float>& buffer)
{
    LevelStats st;
    const int n = buffer.getNumSamples();
    if (n <= 0) return st;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
        const float* d = buffer.getReadPointer(ch);
        double sum = 0.0;
        for (int i = 0; i < n; ++i) sum += d[i];
        // Same float mean removeDCOffset subtracts.
        const float mean = static_cast<float>(sum / static_cast<double>(n));
        st.means.push_back(mean);
        for (int i = 0; i < n; ++i) {
            st.peakRaw = std::max(st.peakRaw, std::abs(d[i]));
            st.peakDc  = std::max(st.peakDc,  std::abs(d[i] - mean));
        }
    }
    return st;
}

void SampleProcessor::applyLevelFlagsToPeaks(float* peaks, int numCols, int channel,
                                             const LevelStats& st, const Flags& f)
{
    const bool haveMean = f.dcOffsetRemoved && channel >= 0
                       && channel < static_cast<int>(st.means.size());
    const float mean = haveMean ? st.means[static_cast<size_t>(channel)] : 0.0f;
    const float peak = f.dcOffsetRemoved ? st.peakDc : st.peakRaw;
    const float gain = (f.normalized && peak >= 1.0e-9f) ? 1.0f / peak : 1.0f;
    if (mean == 0.0f && gain == 1.0f) return;
    for (int c = 0; c < numCols; ++c) {
        float* p = peaks + c * 3;
        p[0] = (p[0] - mean) * gain;
        p[1] = (p[1] - mean) * gain;
        // A column's own mean is not stored; take it as the buffer's (steady DC).
        p[2] = std::sqrt(std::max(0.0f, p[2] * p[2] - mean * mean)) * gain;
    }
}
