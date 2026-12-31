#pragma once
#include <string>

#include "au3-track/Track.h"
#include "trackedit/trackedittypes.h"

namespace au::au3 {
class TrackColor : public TrackAttachment
{
public:
    static TrackColor& Get(const Track* track);
    static TrackColor& Get(Track* track);

    static void Init(size_t index);

    TrackColor(Track& track);
    void Reparent(const std::shared_ptr<Track>& parent) override;
    void CopyTo(Track& track) const override;
    void WriteXMLAttributes(XMLWriter& writer) const override;
    bool HandleXMLAttribute(const std::string_view& attr, const XMLAttributeValueView& valueView) override;

    trackedit::ClipColorIndex GetColorIndex() const;
    void SetColorIndex(trackedit::ClipColorIndex colorIndex);

    void assignColor();
    // A project attachment independent of transient track numbers and display names.
    const std::string& externalKey() const { return mExternalKey; }
    void setExternalKey(const std::string& key) { mExternalKey = key; }

private:
    std::string mExternalKey;
    std::weak_ptr<Track> mTrack;
    trackedit::ClipColorIndex mColorIndex = 0;
};
}
